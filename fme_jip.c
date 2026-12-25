// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// FME: commands of the extender plugins mods lean on most (JIP LN NVSE first), written for this port.
// plugin_names.txt places them at their opcodes and this file gives the ones implemented here their parameters and
// code. The rest stay stubs that report their use.
//
// No code in this file is copied from an extender. Some commands were written after reading, for behaviour, the
// source code of:
//   JIP LN NVSE by jazzisparis (GPL-3.0), https://github.com/jazzisparis/JIP-LN-NVSE
//   JohnnyGuitar NVSE by carxt and contributors (LGPL-2.1), https://github.com/carxt/JohnnyGuitarNVSE
// They are named here as credit. Everything in this file is this project's own code, under GPL-3.0-or-later.
//   callbacks  SetGameMainLoopCallback, SetOnKeyDownEventHandler, SetOnKeyUpEventHandler: scripts called from the
//              frame hook (fme_events_frame) as user functions
//   settings   Get/SetINIFloat, Get/SetINIString: "Section:Key" in Data/Config/<file> (default: <plugin name>.ini)
//   variables  AuxiliaryVariable*: named values kept per form (not written to save games yet)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <time.h>
#include <stdatomic.h>
#include <math.h>
#include <unistd.h>
#include <dirent.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
double fme_call_script(uint32_t id, const double *args, int n, uint32_t this_obj);   // fme_expr.c
int fme_list_add_array(const FMECall *c, double *r);                                 // fme_expr.c
void fnv_input_control(int key, int what, int on);
int rt_dinput_key_down(int dik);
void input_mouse_buttons(uint8_t out[8]);   // host input state: [0] left, [1] right
static void (*fme_mouse_buttons)(uint8_t out[8]) = input_mouse_buttons;
uint32_t fme_str_new(const char *s, uint8_t mod);
int fme_command_entry(uint16_t op, uint32_t *params, uint32_t *exec);
static const FMEInterface *fx;
#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
static uint8_t mod_of(const FMECall *c) {
    return c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff;
}
#define ARGS(n)                                                                                                        \
    FMEArg a[n];                                                                                                       \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    if (!fx->extract_args(c, a, n)) return 1
#define HAS(i) (a[i].type != FME_PARAM_ABSENT)

// ---- callbacks ----
typedef struct {
    uint32_t script;
    int delay, mode, tick;
    uint32_t self;
} LoopCB;   // self: the reference it runs on (0: the player)
typedef struct {
    uint32_t script;
    int key, up;
} KeyCB;
static LoopCB loops[128];
static int nloops;
static KeyCB keys[256];
static int nkeys;
static uint8_t key_was[256], fake_down[256];
int fme_key_down(int k) {
    return rt_dinput_key_down(k) || (k > 0 && k < 256 && fake_down[k]);
}
void fme_fake_key(int k, int down) {
    if (k > 0 && k < 256) fake_down[k] = (uint8_t)(down != 0);
}   // FME_AUTORUN's @keydown / @keyup

// diagnostic (FME_REF_CHECK): a script's reference list, each entry's four words; says when one stops looking like a form
static void ref_check(uint32_t id, const char *when) {
    static int on = -1, said;
    if (on < 0) on = getenv("FME_REF_CHECK") != NULL;
    if (!on || said > 6) return;
    uint32_t s = fx->lookup_form(id);
    if (!s) return;
    char b[900] = "";
    size_t o = 0;
    int bad = 0, n = 0;
    for (uint32_t node = s + 0x44; node && n < 20; node = rds32(node + 4), n++) {
        uint32_t e = rds32(node);
        if (e < 0x10000) break;
        uint32_t f = rds32(e + 8);
        if (f && f < 0x10000) bad = 1;
        o += (size_t)snprintf(b + o, sizeof b - o, " [%08x:%x %x %x %x]", e, rds32(e), rds32(e + 4), f, rds32(e + 12));
    }
    static uint32_t seen[64];
    static int nseen;
    int first = 1;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == id) first = 0;
    if (first && nseen < 64) seen[nseen++] = id;
    if (bad || first) {
        fx->log("refs of %08X (%s, script %08x, count %u)%s:%s", id, when, s, rds32(s + 0x1c), bad ? " BAD" : "", b);
        if (bad) said++;
    }
}
static int c_mainloop(const FMECall *c,
                      double *r) {   // script, add (1), frames between calls (1), modes (3: game + menus)
    ARGS(4);
    if (!a[0].u) return 1;
    uint32_t id = FORM_ID(a[0].u);
    int add = HAS(1) ? (int)a[1].u : 1, at = -1;
    ref_check(id, "registered");
    for (int i = 0; i < nloops; i++)
        if (loops[i].script == id) at = i;
    if (!add) {
        if (at >= 0) {
            loops[at] = loops[--nloops];
            *r = 1;
        }
        return 1;
    }
    if (at < 0) {
        if (nloops >= 128) return 1;
        at = nloops++;
    }
    loops[at] = (LoopCB){id, HAS(2) && a[2].u ? (int)a[2].u : 1, HAS(3) && a[3].u ? (int)a[3].u : 3, 0,
                         c->this_obj ? FORM_ID(c->this_obj) : 0};
    *r = 1;
    return 1;
}
static int key_handler(const FMECall *c, double *r, int up) {   // script, add, key (none when removing: every key)
    ARGS(3);
    if (!a[0].u) return 1;
    uint32_t id = FORM_ID(a[0].u);
    int add = (int)a[1].u, key = HAS(2) ? (int)a[2].u : 0;
    if (!add) {
        for (int i = 0; i < nkeys; i++)
            if (keys[i].script == id && keys[i].up == up && (!key || keys[i].key == key)) {
                keys[i--] = keys[--nkeys];
                *r = 1;
            }
        return 1;
    }
    if (key <= 0 || key > 255) return 1;
    for (int i = 0; i < nkeys; i++)
        if (keys[i].script == id && keys[i].up == up && keys[i].key == key) {
            *r = 1;
            return 1;
        }
    if (nkeys < 256) {
        keys[nkeys++] = (KeyCB){id, key, up};
        key_was[key] = rt_dinput_key_down(key) != 0;
        *r = 1;
    }
    return 1;
}
static int c_keydown(const FMECall *c, double *r) {
    return key_handler(c, r, 0);
}
static int c_keyup(const FMECall *c, double *r) {
    return key_handler(c, r, 1);
}

#include <pthread.h>
#include <sys/stat.h>
pthread_t fme_game_thread;
int fme_game_thread_set;   // the thread the frame hook runs on
// menu mode, as the game's MenuMode command with no arguments has it: InterfaceManager's mode byte (+0xc) is 1 in
// game mode and 2 in menu mode
static int menu_mode(void) {
    uint32_t im = rds32(0x011d8a80u);
    return im && rds8(im + 0xc) == 2;
}
// once a frame, from the frame hook
static void hud_cursor_frame(void);
static void itr_frame(void);
static void later_frame(void);
static void events_dispatch(void);
static void vnv_dispatch(void);
static void vnv_tick(double dt, int menu);
static void vnv_reset(void);
static void vnv_critical(uint32_t actor, uint32_t hit);
static void grads_frame(void);
static unsigned ev_seen[5];
enum {
    EV_HIT,
    EV_HEALTH,
    EV_FIRE,
    EV_MENU_OPEN,
    EV_MENU_CLOSE,
    EV_PROJ_IMPACT,
    EV_CRAFTING,
    EV_LOC_DISCOVER,
    EV_USE_AID,
    EV_KINDS
};
static int nevh[EV_KINDS];   // defined with the events, further down
extern int fme_diamove;
static void msgbox_frame(void);
static void itr_door_update(int reset);
static void jg_camera_frame(void);
void fme_diamove_frame(void);
void fme_events_frame(void) {
    itr_door_update(0);
    jg_camera_frame();
    if (fme_diamove) fme_diamove_frame();
    msgbox_frame();
    {
        void fme_invrefs_frame(void);
        fme_invrefs_frame();
    }
    {
        void fme_kept_locals_frame(void);
        fme_kept_locals_frame();
    }
    {
        void fme_game_events_frame(void);
        fme_game_events_frame();
    }
    {   // the frame's length in game time, for GetSecondsPassed in called scripts
        extern double fme_frame_seconds;
        static double last;
        struct timespec t_;
        clock_gettime(CLOCK_MONOTONIC, &t_);
        double n_ = (double)t_.tv_sec + (double)t_.tv_nsec * 1e-9, d_ = last ? n_ - last : 0;
        last = n_;
        if (d_ > 0.1) d_ = 0.1;
        fme_frame_seconds = d_ * (double)rdsf(0x011ac3a0u);   // the global time multiplier
        if (fx) {
            void fme_delayed_frame(double, int);
            fme_delayed_frame(d_, menu_mode());
            vnv_tick(d_, menu_mode());
        }
    }
    {
        extern pthread_t fme_game_thread;
        extern int fme_game_thread_set;
        fme_game_thread = pthread_self();
        fme_game_thread_set = 1;
    }
    if (!fx) return;
    itr_frame();
    hud_cursor_frame();
    later_frame();
    events_dispatch();
    vnv_dispatch();
    grads_frame();
    if (!nloops && !nkeys) return;
    static double spent;
    static int frames;
    struct timespec ts_;
    clock_gettime(CLOCK_MONOTONIC, &ts_);
    double t0 = ts_.tv_sec + ts_.tv_nsec * 1e-9;
    int menu = -1;
    for (int i = 0; i < nloops; i++) {
        LoopCB cb = loops[i];
        if (cb.mode != 3) {
            if (menu < 0) menu = menu_mode();
            if (!((cb.mode & 1) && !menu) && !((cb.mode & 2) && menu)) continue;
        }
        if (++loops[i].tick < cb.delay) continue;
        loops[i].tick = 0;
        ref_check(cb.script, "before a call");
        {
            uint32_t self = cb.self ? fx->lookup_form(cb.self) : rds32(0x011dea3cu);
            if (cb.self && !self) continue;
            fme_call_script(cb.script, NULL, 0, self);
        }
        ref_check(cb.script, "after a call");
    }
    uint8_t seen[256] = {0};
    for (int i = 0; i < nkeys; i++)
        seen[keys[i].key & 255] = 1;
    for (int k = 1; k < 256; k++) {
        if (!seen[k]) continue;
        int now = rt_dinput_key_down(k) != 0 || fake_down[k], was = key_was[k];
        key_was[k] = (uint8_t)now;
        if (now == was) continue;
        for (int i = 0; i < nkeys; i++)
            if (keys[i].key == k && keys[i].up == !now) {
                {
                    extern int fme_trace_gate;
                    fme_trace_gate = 1;
                }   // FME_TRACE_SCRIPT starts at the first key handler call
                static int said;
                if (said++ < 60 && getenv("FME_ECHO_LOG"))
                    fx->log("key %d %s: calling %08X", k, now ? "down" : "up", keys[i].script);
                double arg = k;
                fme_call_script(keys[i].script, &arg, 1, 0);
            }
    }
    clock_gettime(CLOCK_MONOTONIC, &ts_);
    spent += ts_.tv_sec + ts_.tv_nsec * 1e-9 - t0;
    if (++frames == 300) {
        if (getenv("FME_ECHO_LOG"))
            fx->log(
                "callbacks: %d main-loop, %d key handlers, %.2f ms a frame; events seen: HitMe %u, hits filed %u, health damage %u, shots %u; handlers %d/%d/%d",
                nloops, nkeys, spent / 300 * 1000, ev_seen[3], ev_seen[4], ev_seen[1], ev_seen[2], nevh[0], nevh[1],
                nevh[2]);
        frames = 0;
        spent = 0;
    }
}

// ---- INI settings: Data/Config/<file> ----
typedef struct {
    char file[128], sec[64], key[64];
    char *val;   // keyword lists can span thousands of characters
} IniVal;
static IniVal *ini;
static int nini, cini;
static char ini_loaded[128][128];
static int nloaded;
static int stewie_overrides_loaded;
static void ini_path(const char *file, char *out, size_t n) {
    snprintf(out, n, "%s/Data/Config/%s", rt_game_dir, file);
}
static IniVal *ini_find(const char *file, const char *sec, const char *key, int make) {
    for (int i = 0; i < nini; i++)
        if (!strcasecmp(ini[i].file, file) && !strcasecmp(ini[i].sec, sec) && !strcasecmp(ini[i].key, key))
            return &ini[i];
    if (!make) return NULL;
    if (nini == cini) {
        cini = cini ? cini * 2 : 256;
        ini = realloc(ini, (size_t)cini * sizeof *ini);
    }
    IniVal *v = &ini[nini++];
    memset(v, 0, sizeof *v);
    snprintf(v->file, sizeof v->file, "%s", file);
    snprintf(v->sec, sizeof v->sec, "%s", sec);
    snprintf(v->key, sizeof v->key, "%s", key);
    v->val = calloc(256, 1);
    return v;
}
static void ini_resolve_path(const char *file, char *out, size_t n) {
    char norm[128];
    size_t i = 0;
    for (; file[i] && i + 1 < sizeof norm; i++) norm[i] = file[i] == '\\' ? '/' : file[i];
    norm[i] = 0;
    if (!strncmp(norm, "../", 3) && !strstr(norm + 3, ".."))
        snprintf(out, n, "%s/Data/%s", rt_game_dir, norm + 3);
    else
        ini_path(norm, out, n);
}
static void ini_load_file_into(const char *key_file, const char *disk_path) {
    char *line = NULL, sec[64] = "";
    size_t capacity = 0;
    FILE *f = fopen(disk_path, "r");
    if (!f) return;
    while (getline(&line, &capacity, f) >= 0) {
        char *s = line;
        if (!strncmp(s, "\xef\xbb\xbf", 3)) s += 3;
        while (*s == ' ' || *s == '\t')
            s++;
        s[strcspn(s, "\r\n")] = 0;
        if (*s == ';' || *s == '#' || !*s) continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) {
                *e = 0;
                snprintf(sec, sizeof sec, "%s", s + 1);
            }
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = s, *v = eq + 1;
        for (char *e = eq - 1; e >= k && (*e == ' ' || *e == '\t'); e--)
            *e = 0;
        while (*v == ' ' || *v == '\t')
            v++;
        char *cm = strchr(v, ';');
        if (cm) *cm = 0;
        for (char *e = v + strlen(v) - 1; e >= v && (*e == ' ' || *e == '\t'); e--)
            *e = 0;
        IniVal *entry = ini_find(key_file, sec, k, 1);
        size_t n = strlen(v) + 1;
        if (n > 256) {
            char *long_value = realloc(entry->val, n);
            if (!long_value) continue;
            entry->val = long_value;
        }
        memcpy(entry->val, v, n);
    }
    free(line);
    fclose(f);
}
static void ini_load(const char *file) {
    for (int i = 0; i < nloaded; i++)
        if (!strcasecmp(ini_loaded[i], file)) return;
    if (nloaded < 128) snprintf(ini_loaded[nloaded++], 128, "%s", file);
    char p[1500];
    ini_resolve_path(file, p, sizeof p);
    ini_load_file_into(file, p);
}
static int ini_save(const char *file) {
    char p[1500];
    ini_resolve_path(file, p, sizeof p);
    FILE *f = fopen(p, "w");
    if (!f) {
        char dir[1500];
        snprintf(dir, sizeof dir, "%s", p);
        char *slash = strrchr(dir, '/');
        if (slash) {
            *slash = 0;
            size_t base = strlen(rt_game_dir);
            while (base > 1 && rt_game_dir[base - 1] == '/') base--;
            char *q = dir;
            if (base && !strncmp(dir, rt_game_dir, base) && (dir[base] == 0 || dir[base] == '/'))
                q = dir + base;
            while ((q = strchr(q + 1, '/')) != NULL) {
                *q = 0;
                mkdir(dir, 0755);
                *q = '/';
            }
            mkdir(dir, 0755);
            f = fopen(p, "w");
        } else {
            f = fopen(p, "w");
        }
    }
    if (!f) return 0;
    char done[64][64];
    int nd = 0;
    for (int i = 0; i < nini; i++) {
        if (strcasecmp(ini[i].file, file)) continue;
        int seen = 0;
        for (int k = 0; k < nd; k++)
            if (!strcasecmp(done[k], ini[i].sec)) seen = 1;
        if (seen || nd >= 64) continue;
        snprintf(done[nd++], 64, "%s", ini[i].sec);
        fprintf(f, "[%s]\n", ini[i].sec);
        for (int j = i; j < nini; j++)
            if (!strcasecmp(ini[j].file, file) && !strcasecmp(ini[j].sec, ini[i].sec))
                fprintf(f, "%s=%s\n", ini[j].key, ini[j].val);
        fprintf(f, "\n");
    }
    fclose(f);
    return 1;
}
static void ini_normalize_name(const char *file, char *name, size_t n) {
    snprintf(name, n, "%s", file);
    for (char *p = name; *p; p++)
        if (*p == '\\') *p = '/';
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (!strchr(base, '.')) strncat(name, ".ini", n - strlen(name) - 1);
}
// "Section:Key" and the file (default: the calling plugin's name with .ini)
static IniVal *ini_arg(const FMECall *c, const char *path, const FMEArg *file, int make, char *fname, size_t fn) {
    if (file && file->type != FME_PARAM_ABSENT && file->s[0])
        ini_normalize_name(file->s, fname, fn);
    else {
        uint32_t dh = rds32(0x011c3f2cu), m = mod_of(c), tf = dh && m < 255 ? rds32(dh + 0x21c + 4u * m) : 0;
        snprintf(fname, fn, "%s", tf ? (const char *)gp(tf + 0x20) : "fme");
        char *dot = strrchr(fname, '.');
        if (dot) *dot = 0;
    }
    if (!strrchr(fname, '.')) strncat(fname, ".ini", fn - strlen(fname) - 1);
    char sec[64];
    snprintf(sec, sizeof sec, "%s", path);
    char *colon = strchr(sec, ':');
    if (!colon) colon = strchr(sec, '\\');
    if (!colon) colon = strchr(sec, '/');
    if (!colon) return NULL;
    *colon = 0;
    ini_load(fname);
    return ini_find(fname, sec, colon + 1, make);
}
// The Mod Configuration Menu's own two (MCM.dll): GetModINISetting "File/Section/Key" reads a number from
// Data/Config/File.ini, 0 when the file, section or key isn't there or the path lacks a part. SetModINISetting
// "File/Section/Key" value writes it as %.4f, replacing that line alone (a comment after the old value goes with it,
// as on Windows), adding the section or the key when missing; it answers 0.
static int mod_ini_parts(const char *path, char *file, size_t fn, char *sec, size_t sn, char *key, size_t kn) {
    const char *a = strchr(path, '/'), *b = a ? strchr(a + 1, '/') : NULL;
    if (!a || !b || a == path || b == a + 1 || !b[1]) return 0;
    snprintf(file, fn, "%.*s.ini", (int)(a - path), path);
    snprintf(sec, sn, "%.*s", (int)(b - a - 1), a + 1);
    snprintf(key, kn, "%s", b + 1);
    return 1;
}
static int c_getmodini(const FMECall *c, double *r) {
    ARGS(1);
    char file[128], sec[64], key[64];
    if (!mod_ini_parts(a[0].s, file, sizeof file, sec, sizeof sec, key, sizeof key)) return 1;
    ini_load(file);
    IniVal *v = ini_find(file, sec, key, 0);
    if (v) *r = strtod(v->val, NULL);
    return 1;
}
static int c_setmodini(const FMECall *c, double *r) {
    ARGS(2);
    char file[128], sec[64], key[64], p[1500], line[700];
    if (!mod_ini_parts(a[0].s, file, sizeof file, sec, sizeof sec, key, sizeof key)) return 1;
    ini_load(file);
    snprintf(ini_find(file, sec, key, 1)->val, 256, "%.4f", (double)a[1].f);
    ini_path(file, p, sizeof p);
    // the file's lines, with the one line changed or added
    char **lines = NULL;
    int n = 0, cap = 0, in_sec = 0, sec_end = -1, done = 0;
    FILE *f = fopen(p, "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        const char *t = line + strspn(line, " \t");
        if (*t == '[') {
            const char *e = strchr(t, ']');
            in_sec = e && (size_t)(e - t - 1) == strlen(sec) && !strncasecmp(t + 1, sec, strlen(sec));
        } else if (in_sec && !done) {
            const char *eq = strchr(t, '=');
            size_t kl = eq ? (size_t)(eq - t) : 0;
            while (kl && (t[kl - 1] == ' ' || t[kl - 1] == '\t'))
                kl--;
            if (eq && kl == strlen(key) && !strncasecmp(t, key, kl)) {
                snprintf(line, sizeof line, "%s=%.4f", key, (double)a[1].f);
                done = 1;
            }
        }
        if (n == cap) lines = realloc(lines, sizeof *lines * (size_t)(cap = cap ? cap * 2 : 64));
        lines[n++] = strdup(line);
        if (in_sec && *t) sec_end = n;   // after the section's last line that isn't empty
    }
    if (f) fclose(f);
    f = fopen(p, "w");
    if (!f) {
        char d[1400];
        snprintf(d, sizeof d, "%s/Data/Config", rt_game_dir);
        extern int mkdir(const char *, unsigned short);
        mkdir(d, 0755);
        f = fopen(p, "w");
    }
    for (int i = 0; f && i <= n; i++) {
        if (!done && i == sec_end) fprintf(f, "%s=%.4f\r\n", key, (double)a[1].f);
        if (i < n) fprintf(f, "%s\r\n", lines[i]);
    }
    if (f && !done && sec_end < 0) fprintf(f, "[%s]\r\n%s=%.4f\r\n", sec, key, (double)a[1].f);
    if (f) fclose(f);
    for (int i = 0; i < n; i++)
        free(lines[i]);
    free(lines);
    return 1;
}
static int c_getinifloat(const FMECall *c, double *r) {
    ARGS(2);
    char f[128];
    IniVal *v = ini_arg(c, a[0].s, &a[1], 0, f, sizeof f);
    if (v) *r = strtod(v->val, NULL);
    return 1;
}
static int c_setinifloat(const FMECall *c, double *r) {
    ARGS(3);
    char f[128];
    IniVal *v = ini_arg(c, a[0].s, &a[2], 1, f, sizeof f);
    if (v) {
        snprintf(v->val, 256, "%g", (double)a[1].f);
        ini_save(f);
        *r = 1;
    }
    return 1;
}
static int c_getinistring(const FMECall *c, double *r) {
    ARGS(2);
    char f[128];
    IniVal *v = ini_arg(c, a[0].s, &a[1], 0, f, sizeof f);
    *r = fme_str_new(v ? v->val : "", mod_of(c));
    return 1;
}
static int c_setinistring(const FMECall *c, double *r) {
    ARGS(3);
    char f[128];
    IniVal *v = ini_arg(c, a[0].s, &a[2], 1, f, sizeof f);
    if (v) {
        snprintf(v->val, 256, "%s", a[1].s);
        ini_save(f);
        *r = 1;
    }
    return 1;
}

// ---- auxiliary variables: named values on a form, each a small array of numbers, forms or strings ----
enum { AUX_NONE, AUX_FLOAT, AUX_REF, AUX_STR = 4 };
typedef struct {
    int type;
    double n;
    char *s;
} AuxVal;
typedef struct {
    uint32_t owner;
    uint8_t mod;
    char name[48];
    AuxVal *v;
    int n;
} Aux;
static Aux *aux;
static int naux, caux;
static uint8_t aux_mod(const FMECall *c, const char *name) {
    return name[0] == '_' || name[1] == '_' ? 0xff : mod_of(c);
}   // _name: shared between plugins
static Aux *aux_find(const FMECall *c, const char *name, uint32_t owner, int make) {
    uint8_t mod = aux_mod(c, name);
    for (int i = 0; i < naux; i++)
        if (aux[i].owner == owner && aux[i].mod == mod && !strcasecmp(aux[i].name, name)) return &aux[i];
    if (!make) return NULL;
    if (naux == caux) {
        caux = caux ? caux * 2 : 256;
        aux = realloc(aux, (size_t)caux * sizeof *aux);
    }
    Aux *v = &aux[naux++];
    memset(v, 0, sizeof *v);
    v->owner = owner;
    v->mod = mod;
    snprintf(v->name, sizeof v->name, "%s", name);
    return v;
}
// for the co-save: the permanent ones (a name starting with * is temporary and is not saved)
static int aux_saved(const Aux *v) {
    return v->name[0] != '*';
}
int fme_aux_count(void) {
    return naux;
}
int fme_aux_info(int i, uint32_t *owner, uint8_t *mod, const char **name, int *n) {
    if (i < 0 || i >= naux || !aux_saved(&aux[i])) return 0;
    *owner = aux[i].owner;
    *mod = aux[i].mod;
    *name = aux[i].name;
    *n = aux[i].n;
    return 1;
}
int fme_aux_value(int i, int k, int *type, double *num, const char **text) {
    AuxVal *v = &aux[i].v[k];
    *type = v->type;
    *num = v->n;
    *text = v->s ? v->s : "";
    return 1;
}
void fme_aux_clear_saved(void) {
    for (int i = 0; i < naux; i++)
        if (aux_saved(&aux[i])) {
            for (int k = 0; k < aux[i].n; k++)
                free(aux[i].v[k].s);
            free(aux[i].v);
            aux[i] = aux[--naux];
            i--;
        }
}
void fme_aux_put(uint32_t owner, uint8_t mod, const char *name, int type, double num,
                 const char *text) {   // appends a value
    Aux *v = NULL;
    for (int i = 0; i < naux && !v; i++)
        if (aux[i].owner == owner && aux[i].mod == mod && !strcasecmp(aux[i].name, name)) v = &aux[i];
    if (!v) {
        if (naux == caux) {
            caux = caux ? caux * 2 : 256;
            aux = realloc(aux, (size_t)caux * sizeof *aux);
        }
        v = &aux[naux++];
        memset(v, 0, sizeof *v);
        v->owner = owner;
        v->mod = mod;
        snprintf(v->name, sizeof v->name, "%s", name);
    }
    v->v = realloc(v->v, (size_t)(v->n + 1) * sizeof *v->v);
    AuxVal *x = &v->v[v->n++];
    memset(x, 0, sizeof *x);
    x->type = type;
    x->n = num;
    x->s = text ? strdup(text) : NULL;
}
static uint32_t aux_owner(const FMECall *c, const FMEArg *form) {
    uint32_t f = form->type != FME_PARAM_ABSENT && form->u ? form->u : c->this_obj;
    return f ? FORM_ID(f) : 0;
}
static AuxVal *aux_get(const FMECall *c, const FMEArg *name, const FMEArg *index, const FMEArg *form) {
    Aux *v = aux_find(c, name->s, aux_owner(c, form), 0);
    int i = index->type != FME_PARAM_ABSENT ? (int)index->u : 0;
    return v && i >= 0 && i < v->n ? &v->v[i] : NULL;
}
static AuxVal *aux_slot(const FMECall *c, const FMEArg *name, const FMEArg *index,
                        const FMEArg *form) {   // index -1 appends
    Aux *v = aux_find(c, name->s, aux_owner(c, form), 1);
    int i = index->type != FME_PARAM_ABSENT ? (int)index->u : 0;
    if (i < 0) i = v->n;
    if (i > 4096) return NULL;
    if (i >= v->n) {
        v->v = realloc(v->v, (size_t)(i + 1) * sizeof *v->v);
        memset(v->v + v->n, 0, (size_t)(i + 1 - v->n) * sizeof *v->v);
        v->n = i + 1;
    }
    free(v->v[i].s);
    v->v[i].s = NULL;
    return &v->v[i];
}
static void aux_drop(Aux *v) {
    for (int i = 0; i < v->n; i++)
        free(v->v[i].s);
    free(v->v);
    *v = aux[--naux];
}
static int c_auxgetfloat(const FMECall *c, double *r) {
    ARGS(3);
    AuxVal *v = aux_get(c, &a[0], &a[1], &a[2]);
    if (v && v->type == AUX_FLOAT) *r = v->n;
    return 1;
}
static int c_auxsetfloat(const FMECall *c, double *r) {
    ARGS(4);
    AuxVal *v = aux_slot(c, &a[0], &a[2], &a[3]);
    if (v) {
        v->type = AUX_FLOAT;
        v->n = a[1].f;
        *r = 1;
    }
    return 1;
}
static int c_auxgetref(const FMECall *c, double *r) {
    ARGS(3);
    AuxVal *v = aux_get(c, &a[0], &a[1], &a[2]);
    uint64_t id = v && v->type == AUX_REF ? (uint32_t)v->n : 0;
    memcpy(r, &id, 8);
    return 1;
}
static int c_auxsetref(const FMECall *c, double *r) {
    ARGS(4);
    AuxVal *v = aux_slot(c, &a[0], &a[2], &a[3]);
    if (v) {
        v->type = AUX_REF;
        v->n = a[1].u ? FORM_ID(a[1].u) : 0;
        *r = 1;
    }
    return 1;
}
static int c_auxgetstring(const FMECall *c, double *r) {
    ARGS(3);
    AuxVal *v = aux_get(c, &a[0], &a[1], &a[2]);
    *r = fme_str_new(v && v->type == AUX_STR ? v->s : "", mod_of(c));
    return 1;
}
static int c_auxsetstring(const FMECall *c, double *r) {
    ARGS(4);
    AuxVal *v = aux_slot(c, &a[0], &a[2], &a[3]);
    if (v) {
        v->type = AUX_STR;
        v->s = strdup(a[1].s);
        *r = 1;
    }
    return 1;
}
static int c_auxgettype(const FMECall *c, double *r) {
    ARGS(3);
    AuxVal *v = aux_get(c, &a[0], &a[1], &a[2]);
    *r = v ? v->type : 0;
    return 1;
}
static int c_auxsize(const FMECall *c, double *r) {
    ARGS(2);
    Aux *v = aux_find(c, a[0].s, aux_owner(c, &a[1]), 0);
    *r = v ? v->n : 0;
    return 1;
}
static int c_auxerase(const FMECall *c, double *r) {   // name, index (-1: the whole variable), form
    ARGS(3);
    Aux *v = aux_find(c, a[0].s, aux_owner(c, &a[2]), 0);
    if (!v) return 1;
    int i = HAS(1) ? (int)a[1].u : -1;
    if (i < 0) {
        aux_drop(v);
        *r = 1;
        return 1;
    }
    if (i >= v->n) return 1;
    free(v->v[i].s);
    memmove(v->v + i, v->v + i + 1, (size_t)(v->n - i - 1) * sizeof *v->v);
    if (!--v->n) aux_drop(v);
    *r = 1;
    return 1;
}
static int c_auxeraseall(const FMECall *c,
                         double *r) {   // kind (unused here), form: every variable of this plugin on the form
    ARGS(2);
    uint32_t owner = aux_owner(c, &a[1]);
    uint8_t mod = mod_of(c);
    for (int i = 0; i < naux; i++)
        if (aux[i].owner == owner && (aux[i].mod == mod || aux[i].mod == 0xff)) {
            aux_drop(&aux[i--]);
            (*r)++;
        }
    return 1;
}

// ---- game controllers: the port has no gamepad input yet, so none is connected and nothing is pressed ----
static int c_none(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}
static int c_none1(const FMECall *c, double *r) {
    ARGS(1);
    return 1;
}
static int c_none2(const FMECall *c, double *r) {
    ARGS(2);
    return 1;
}

// JohnnyGuitar's render-update handler: add (1) or remove, script. Called once a frame like a main-loop callback
static int c_renderupdate(const FMECall *c, double *r) {
    ARGS(4);
    if (!a[1].u) return 1;
    uint32_t id = FORM_ID(a[1].u);
    int at = -1;
    for (int i = 0; i < nloops; i++)
        if (loops[i].script == id) at = i;
    if (!a[0].u) {
        if (at >= 0) {
            loops[at] = loops[--nloops];
            *r = 1;
        }
        return 1;
    }
    if (at < 0) {
        if (nloops >= 128) return 1;
        at = nloops++;
    }
    loops[at] = (LoopCB){id, 1, 3, 0, 0};
    *r = 1;
    return 1;
}

// ---- interface: tiles made from templates, gradual values, and UIO-style menu extensions ----
// Mods add to the game's menus with prefab XML files. With the UI Organizer plugin a file in Data/uio/public names
// them: a line "prefab path::MenuName" and a line with its condition ("true", or a plugin that has to be loaded).
// fme_menu_xml (below) puts them into the menu as the game reads its XML; InjectUIXML reads one into a tile later
// (Tile::ReadFile, which also gives the menu the file's templates).
#define FNV_INTERFACE 0x011d8a80u       // InterfaceManager*: +0x9c the root tile of the menus
#define FNV_TILE_CHILD 0x00a03da0u      // Tile::GetChildByName(name) (thiscall)
#define FNV_TILE_TRAIT 0x00a01860u      // Tile::TextToTrait(name) (cdecl)
#define FNV_TILE_GETVAL 0x00a01000u     // Tile::GetOrCreateValue(trait) (thiscall)
#define FNV_VALUE_SETF 0x00a0a270u      // Tile::Value::SetFloat(float, clear actions) (thiscall)
#define FNV_TILE_READFILE 0x00a01b00u   // Tile::ReadFile(path) (thiscall): the new tile
#define FNV_TILE_MENU 0x00a03c90u       // Tile::GetMenu (thiscall)
#define FNV_MENU_TEMPLATE 0x00a1ddb0u   // Menu::RenderTemplate(parent, name, last) (thiscall): the new tile
#define FNV_TILE_FADE 0x00a07c60u       // Tile::AddFadeControl(trait, start, end, seconds, type) (thiscall)
#define FNV_STRING_SET 0x004037f0u      // BSString::Set(text, capacity) (thiscall); a tile's name is at +0x20
int fme_format(char *out, size_t n, const char *fmt, const FMEArg *args, int nargs);
uint32_t fme_ui_tile(const char *path);   // fme_nvse_ui.c
static uint32_t ui_tile(const char *path) {
    return fme_ui_tile(path);
}
static int given_args(const FMEArg *a, int n) {
    int g = 0;
    while (g < n && a[g].type != FME_PARAM_ABSENT)
        g++;
    return g;
}
// Console "line" with format arguments: the line run as if typed into the console; 1 when it compiled and ran
static int c_console(const FMECall *c, double *r) {
    ARGS(21);
    int fme_console_run(const char *line);
    char text[1024];
    fme_format(text, sizeof text, a[0].s, a + 1, given_args(a, 21) - 1);
    *r = fme_console_run(text) ? 1 : 0;
    return 1;
}
// AddTileFromTemplate "tile path|template|new name" with format arguments
static int c_addtile(const FMECall *c, double *r) {
    ARGS(21);
    char text[1024];
    fme_format(text, sizeof text, a[0].s, a + 1, given_args(a, 21) - 1);
    char *tmpl = strchr(text, '|');
    if (!tmpl) return 1;
    *tmpl++ = 0;
    char *name = strchr(tmpl, '|');
    if (name) *name++ = 0;
    uint32_t parent = ui_tile(text), menu = parent ? fx->call_this(FNV_TILE_MENU, parent, 0, NULL) : 0;
    if (!menu) return 1;
    uint32_t g = gstrdup(tmpl), ta[3] = {parent, g, 0}, tile = fx->call_this(FNV_MENU_TEMPLATE, menu, 3, ta);
    gfree(g);
    if (tile && name && *name) {
        uint32_t n = gstrdup(name), sa[2] = {n, 0};
        fx->call_this(FNV_STRING_SET, tile + 0x20, 2, sa);
        gfree(n);
    }
    *r = tile != 0;
    return 1;
}
// SetUIFloatGradual "tile path/trait" start [end seconds mode]: the value moved from start to end over the time, by
// the frame hook (the value found again by its path each frame, since scripts destroy and remake these tiles).
// Mode 0: once. 1: there and back, once. 2: back and forth until set again. With only a start it is set at once.
typedef struct {
    char path[256];
    float from, to, secs;
    int mode;
    double t0;
} Grad;
static Grad grads[64];
static int ngrads;
static double now_s(void);
static uint32_t ui_val(const char *path) {
    char buf[256];
    snprintf(buf, sizeof buf, "%s", path);
    char *last = strrchr(buf, '/'), *bs = strrchr(buf, '\\');
    if (bs > last) last = bs;
    if (!last) return 0;
    *last++ = 0;
    uint32_t tile = ui_tile(buf);
    if (!tile) return 0;
    uint32_t g = gstrdup(last), trait = fx->call(FNV_TILE_TRAIT, 1, &g);
    gfree(g);
    return trait == 0x80000000u ? 0 : fx->call_this(FNV_TILE_GETVAL, tile, 1, &trait);
}
static void ui_setf(uint32_t v, float f) {
    uint32_t sa[2];
    memcpy(&sa[0], &f, 4);
    sa[1] = 1;
    fx->call_this(FNV_VALUE_SETF, v, 2, sa);
}
static int c_uigradual(const FMECall *c, double *r) {
    ARGS(5);
    if (!HAS(1)) return 1;
    for (int i = 0; i < ngrads; i++)
        if (!strcasecmp(grads[i].path, a[0].s)) grads[i--] = grads[--ngrads];
    uint32_t v = ui_val(a[0].s);
    if (!v) return 1;
    ui_setf(v, a[1].f);
    *r = 1;
    if (!HAS(2) || !HAS(3) || !(a[3].f > 0) || ngrads >= 64) {
        if (HAS(2) && !(HAS(3) && a[3].f > 0)) ui_setf(v, a[2].f);
        return 1;
    }
    Grad *g = &grads[ngrads++];
    snprintf(g->path, sizeof g->path, "%s", a[0].s);
    g->from = a[1].f;
    g->to = a[2].f;
    g->secs = a[3].f;
    g->mode = HAS(4) ? (int)a[4].u : 0;
    g->t0 = now_s();
    return 1;
}
static void grads_frame(void) {
    if (!ngrads) return;
    double t = now_s();
    for (int i = 0; i < ngrads; i++) {
        Grad *g = &grads[i];
        uint32_t v = ui_val(g->path);
        double k = (t - g->t0) / g->secs;
        int done = 0;
        if (g->mode == 0) {
            if (k >= 1) {
                k = 1;
                done = 1;
            }
        } else {
            if (g->mode == 1 && k >= 2) {
                k = 2;
                done = 1;
            }
            k = fmod(k, 2.0);
            if (k > 1) k = 2 - k;
        }
        if (v) ui_setf(v, g->from + (g->to - g->from) * (float)k);
        if (!v || done) grads[i--] = grads[--ngrads];
    }
}
static int c_unloadui(const FMECall *c, double *r) {   // the tile and its children destroyed (its deleting destructor)
    ARGS(1);
    uint32_t tile = ui_tile(a[0].s);
    if (!tile || !strpbrk(a[0].s, "/\\")) return 1;   // never a whole menu
    uint32_t one = 1;
    fx->call_this(rds32(rds32(tile)), tile, 1, &one);
    *r = 1;
    return 1;
}
static int c_injectxml(const FMECall *c, double *r) {   // InjectUIXML "tile path" "xml path"
    ARGS(2);
    uint32_t tile = ui_tile(a[0].s);
    if (!tile) return 1;
    uint32_t g = gstrdup(a[1].s);
    *r = fx->call_this(FNV_TILE_READFILE, tile, 1, &g) != 0;
    gfree(g);
    return 1;
}

typedef struct {
    char prefab[160], menu[128], elem[64];
} Prefab;
static Prefab *prefabs;
static int prefab_capacity;
static int nprefabs = -1;
// The hook must actually have run before advertising the menu service.
int fme_ui_prefabs_active(void) { return nprefabs >= 0; }
static int plugin_loaded(const char *name) {
    uint32_t dh = rds32(0x011c3f2cu), n = dh ? rds32(dh + 0x218) : 0;
    if (!n) return 1;   // asked before the plugins are loaded: taken as there
    for (uint32_t i = 0; i < n && i < 255; i++) {
        uint32_t f = rds32(dh + 0x21c + 4 * i);
        if (f && !strcasecmp((const char *)gp(f + 0x20), name)) return 1;
    }
    return 0;
}
static const char *uio_ws(const char *s) { while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++; return s; }
static int uio_ieq_n(const char *a, const char *b, size_t n) { return strncasecmp(a, b, n) == 0; }
static int uio_has_suffix_ci(const char *s, size_t n, const char *suf) {
    size_t m = strlen(suf);
    return n >= m && !strncasecmp(s + n - m, suf, m);
}
static int uio_atom_eval(const char *tok, size_t n) {
    while (n && (tok[n - 1] == ' ' || tok[n - 1] == '\t' || tok[n - 1] == '\r' || tok[n - 1] == '\n')) n--;
    while (n && (*tok == ' ' || *tok == '\t' || *tok == '\r' || *tok == '\n')) { tok++; n--; }
    if (n == 0) return 0;
    if ((n == 4 && uio_ieq_n(tok, "true", 4))) return 1;
    if ((n == 5 && uio_ieq_n(tok, "false", 5))) return 0;
    if (n == 4 && uio_ieq_n(tok, "vui+", 4)) return plugin_loaded("Vanilla UI Plus.esp");
    if ((n == 4 && uio_ieq_n(tok, "darn", 4)) || (n == 6 && uio_ieq_n(tok, "darnui", 6)))
        return plugin_loaded("DarNifiedUINV.esp") || plugin_loaded("DarNifiedUINV.esm");
    if (tok[0] == '#') {
        const char *rel = tok + 1;
        size_t rn = n - 1;
        while (rn && (*rel == ' ' || *rel == '\t')) { rel++; rn--; }
        if (rn == 0) return 0;
        char norm[512];
        size_t j = 0;
        for (size_t i = 0; i < rn && j + 1 < sizeof norm; i++) norm[j++] = rel[i] == '\\' ? '/' : rel[i];
        norm[j] = 0;
        char p[1500];
        if (!strncmp(norm, "../../", 6)) {
            if (strstr(norm + 6, "..")) return 0;
            snprintf(p, sizeof p, "%s/Data/%s", rt_game_dir, norm + 6);
        } else if (!strncmp(norm, "../", 3)) {
            if (strstr(norm + 3, "..")) return 0;
            snprintf(p, sizeof p, "%s/Data/Menus/%s", rt_game_dir, norm + 3);
        } else {
            if (strstr(norm, "..")) return 0;
            snprintf(p, sizeof p, "%s/Data/Menus/Prefabs/%s", rt_game_dir, norm);
        }
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); return 1; }
        return 0;
    }
    if (uio_has_suffix_ci(tok, n, ".esp") || uio_has_suffix_ci(tok, n, ".esm")) {
        char name[256];
        size_t m = n < sizeof name - 1 ? n : sizeof name - 1;
        memcpy(name, tok, m);
        name[m] = 0;
        return plugin_loaded(name);
    }
    return 0;
}
static int uio_parse_or(const char **pp);
static int uio_parse_primary(const char **pp) {
    const char *p = uio_ws(*pp);
    if (*p == '!') { p++; int v = uio_parse_primary(&p); *pp = p; return !v; }
    if (*p == '(') {
        p++;
        int v = uio_parse_or(&p);
        p = uio_ws(p);
        if (*p == ')') p++;
        *pp = p;
        return v;
    }
    const char *start = p;
    while (*p && *p != '&' && *p != '|' && *p != ')' ) p++;
    /* trim trailing spaces from token end */
    const char *end = p;
    *pp = p;
    return uio_atom_eval(start, (size_t)(end - start));
}
static int uio_parse_and(const char **pp) {
    int v = uio_parse_primary(pp);
    for (;;) {
        const char *p = uio_ws(*pp);
        if (p[0] == '&' && p[1] == '&') { p += 2; *pp = p; int r = uio_parse_primary(pp); v = v && r; }
        else break;
    }
    return v;
}
static int uio_parse_or(const char **pp) {
    int v = uio_parse_and(pp);
    for (;;) {
        const char *p = uio_ws(*pp);
        if (p[0] == '|' && p[1] == '|') { p += 2; *pp = p; int r = uio_parse_and(pp); v = v || r; }
        else break;
    }
    return v;
}
static int uio_cond_eval(const char *expr) {
    const char *p = expr ? expr : "";
    return uio_parse_or(&p);
}
static char *uio_trim(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
    *e = 0;
    return s;
}
static int uio_debug_mode;
static void prefabs_read(void) {
    nprefabs = 0;
    uio_debug_mode = 0;
    if (rt_game_dir[0]) {
        const char *file = "../uio/settings.ini";
        ini_load(file);
        IniVal *debug = ini_find(file, "General", "bDebugMode", 0);
        uio_debug_mode = debug && atoi(debug->val) != 0;
    }
    for (int pass = 0; pass < 2; pass++) {
        char dir[1300];
        snprintf(dir, sizeof dir, "%s/Data/uio/%s", rt_game_dir, pass ? "private" : "public");
        DIR *d = opendir(dir);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            size_t l = strlen(de->d_name);
            if (l < 5 || strcasecmp(de->d_name + l - 4, ".txt")) continue;
            char p[1700], line[400], cond[400];
            snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
            FILE *f = fopen(p, "r");
            if (!f) continue;
            while (fgets(line, sizeof line, f)) {
                char *s = uio_trim(line);
                if (!*s || *s == ';') continue;
                char *sep1 = strstr(s, "::");
                if (!sep1) continue;
                *sep1 = 0;
                char *pref = uio_trim(s);
                char *target = sep1 + 2;
                char *elem = "";
                char *sep2 = strstr(target, "::");
                if (sep2) { *sep2 = 0; elem = uio_trim(sep2 + 2); }
                target = uio_trim(target);
                cond[0] = 0;
                while (fgets(cond, sizeof cond, f)) {
                    char *c = uio_trim(cond);
                    if (*c && *c != ';') { memmove(cond, c, strlen(c) + 1); break; }
                    cond[0] = 0;
                }
                if (!cond[0]) continue;
                if (!uio_cond_eval(cond)) continue;
                if (nprefabs == prefab_capacity) {
                    if (prefab_capacity >= 65536) {
                        if (fx && fx->log) fx->log("menu extensions: too many prefab entries");
                        fclose(f);
                        closedir(d);
                        return;
                    }
                    int cap = prefab_capacity ? prefab_capacity * 2 : 128;
                    Prefab *more = realloc(prefabs, (size_t)cap * sizeof *prefabs);
                    if (!more) {
                        if (fx && fx->log) fx->log("menu extensions: could not allocate another %d entries", cap);
                        fclose(f);
                        closedir(d);
                        return;
                    }
                    prefabs = more;
                    prefab_capacity = cap;
                }
                Prefab *pf = &prefabs[nprefabs++];
                memset(pf, 0, sizeof *pf);
                for (char *q = pref; *q; q++) if (*q == '\\') *q = '/';
                for (char *q = target; *q; q++) if (*q == '\\') *q = '/';
                snprintf(pf->prefab, sizeof pf->prefab, "%s", pref);
                snprintf(pf->menu, sizeof pf->menu, "%s", target);
                snprintf(pf->elem, sizeof pf->elem, "%s", elem);
                if (uio_debug_mode && fx && fx->log)
                    fx->log("uio debug: %s -> %s::%s", pref, target, elem);
            }
            fclose(f);
        }
        if (d) closedir(d);
    }
    // Built-in legacy UIO entry: The Mod Configuration Menu ships menus/prefabs/MCM/MCM.xml without a Data/uio/*.txt
    // manifest and relies on UIO to inject it into StartMenu when another UI mod (e.g. Vanilla UI Plus) owns start_menu.xml.
    if (plugin_loaded("The Mod Configuration Menu.esp")) {
        int has_mcm = 0;
        for (int i = 0; i < nprefabs; i++)
            if (!strcasecmp(prefabs[i].menu, "StartMenu") && !strcasecmp(prefabs[i].prefab, "MCM/MCM.xml")) {
                has_mcm = 1;
                break;
            }
        if (!has_mcm) {
            if (nprefabs == prefab_capacity) {
                int cap = prefab_capacity ? prefab_capacity * 2 : 128;
                Prefab *more = realloc(prefabs, (size_t)cap * sizeof *prefabs);
                if (more) {
                    prefabs = more;
                    prefab_capacity = cap;
                }
            }
            if (nprefabs < prefab_capacity) {
                Prefab *pf = &prefabs[nprefabs++];
                memset(pf, 0, sizeof *pf);
                snprintf(pf->prefab, sizeof pf->prefab, "MCM/MCM.xml");
                snprintf(pf->menu, sizeof pf->menu, "StartMenu");
                pf->elem[0] = 0;
            }
        }
    }
    if (nprefabs && fx && fx->log) fx->log("menu extensions: %d prefabs listed in Data/uio", nprefabs);
}
static const char *xml_skip_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }
static const char *xml_skip_comment_or_pi(const char *p, const char *end) {
    if (p + 4 <= end && !memcmp(p, "<!--", 4)) {
        const char *q = p + 4;
        while (q + 3 <= end && memcmp(q, "-->", 3)) q++;
        return q + 3 <= end ? q + 3 : end;
    }
    if (p + 2 <= end && !memcmp(p, "<?", 2)) {
        const char *q = p + 2;
        while (q + 2 <= end && memcmp(q, "?>", 2)) q++;
        return q + 2 <= end ? q + 2 : end;
    }
    return NULL;
}
static int xml_is_name_char(int c) { return isalnum((unsigned char)c) || c == '_' || c == ':' || c == '-' || c == '.' || c == '+'; }
static const char *xml_tag_name_end(const char *p, const char *end) {
    const char *q = p;
    while (q < end && xml_is_name_char(*q)) q++;
    return q;
}
static const char *xml_tag_end(const char *p, const char *end) {
    char quote = 0;
    for (; p < end; p++) {
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '>') {
            return p;
        }
    }
    return NULL;
}
static int xml_tag_self_closing(const char *tag, const char *gt) {
    for (const char *p = gt - 1; p > tag; p--) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') continue;
        return *p == '/';
    }
    return 0;
}
static int xml_attr_has_name_ci(const char *attrs, size_t attrs_len, const char *name, const char *want) {
    const char *p = attrs, *end = attrs + attrs_len;
    size_t want_len = strlen(want);
    while (p < end) {
        while (p < end && !xml_is_name_char(*p)) p++;
        const char *ns = p;
        while (p < end && xml_is_name_char(*p)) p++;
        size_t nl = (size_t)(p - ns);
        const char *q = xml_skip_ws(p);
        if (q >= end || *q != '=') { p = q; continue; }
        q = xml_skip_ws(q + 1);
        if (q >= end || (*q != '"' && *q != '\'')) { p = q; continue; }
        char quote = *q++;
        const char *vs = q;
        while (q < end && *q != quote) q++;
        size_t vl = (size_t)(q - vs);
        if (q < end) q++;
        if (nl == strlen(name) && !strncasecmp(ns, name, nl) && vl == want_len && !strncasecmp(vs, want, vl)) return 1;
        p = q;
    }
    return 0;
}
static int xml_get_attr_ci(const char *attrs, size_t attrs_len, const char *name, char *out, size_t outn) {
    const char *p = attrs, *end = attrs + attrs_len;
    while (p < end) {
        while (p < end && !xml_is_name_char(*p)) p++;
        const char *ns = p;
        while (p < end && xml_is_name_char(*p)) p++;
        size_t nl = (size_t)(p - ns);
        const char *q = xml_skip_ws(p);
        if (q >= end || *q != '=') { p = q; continue; }
        q = xml_skip_ws(q + 1);
        if (q >= end || (*q != '"' && *q != '\'')) { p = q; continue; }
        char quote = *q++;
        const char *vs = q;
        while (q < end && *q != quote) q++;
        size_t vl = (size_t)(q - vs);
        if (q < end) q++;
        if (nl == strlen(name) && !strncasecmp(ns, name, nl)) {
            size_t m = vl < outn - 1 ? vl : outn - 1;
            memcpy(out, vs, m); out[m] = 0;
            return 1;
        }
        p = q;
    }
    return 0;
}
static const char *xml_find_matching_close(const char *xml, size_t len, size_t start_after_open, const char *tag, size_t tag_len) {
    int depth = 1;
    const char *p = xml + start_after_open, *end = xml + len;
    while (p < end) {
        if (*p != '<') { p++; continue; }
        const char *skip = xml_skip_comment_or_pi(p, end);
        if (skip) { p = skip; continue; }
        if (p + 2 <= end && p[1] == '!') {
            const char *gt = xml_tag_end(p + 2, end);
            p = gt ? gt + 1 : end;
            continue;
        }
        if (p + 2 <= end && p[1] == '/') {
            const char *ns = p + 2;
            const char *ne = xml_tag_name_end(ns, end);
            const char *gt = xml_tag_end(ne, end);
            if (!gt) return NULL;
            if ((size_t)(ne - ns) == tag_len && !strncasecmp(ns, tag, tag_len)) {
                depth--;
                if (depth == 0) return p;
            }
            p = gt + 1;
            continue;
        }
        const char *ns = p + 1;
        if (ns >= end || !xml_is_name_char(*ns)) { p++; continue; }
        const char *ne = xml_tag_name_end(ns, end);
        const char *gt = xml_tag_end(ne, end);
        if (!gt) return NULL;
        if ((size_t)(ne - ns) == tag_len && !strncasecmp(ns, tag, tag_len) && !xml_tag_self_closing(p, gt)) depth++;
        p = gt + 1;
    }
    return NULL;
}
static char *fme_xml_inject_into(const char *xml, size_t len, const char *elem, const char *payload, size_t payload_len, size_t *out_len) {
    size_t pos = (size_t)-1;
    const char *end = xml + len;
    if (elem && elem[0]) {
        const char *p = xml;
        while (p < end) {
            if (*p != '<') { p++; continue; }
            const char *skip = xml_skip_comment_or_pi(p, end);
            if (skip) { p = skip; continue; }
            if (p + 2 <= end && p[1] == '!') {
                const char *gt = xml_tag_end(p + 2, end);
                p = gt ? gt + 1 : end;
                continue;
            }
            if (p + 2 <= end && (p[1] == '/' || p[1] == '?')) { p++; continue; }
            const char *ns = p + 1;
            if (ns >= end || !xml_is_name_char(*ns)) { p++; continue; }
            const char *ne = xml_tag_name_end(ns, end);
            const char *gt = xml_tag_end(ne, end);
            if (!gt) break;
            if (!xml_tag_self_closing(p, gt) && xml_attr_has_name_ci(ne, (size_t)(gt - ne), "name", elem)) {
                const char *close = xml_find_matching_close(xml, len, (size_t)(gt + 1 - xml), ns, (size_t)(ne - ns));
                if (close) { pos = (size_t)(close - xml); break; }
            }
            p = gt + 1;
        }
        if (pos == (size_t)-1) return NULL;
    } else {
        const char *last_close = NULL, *p = xml;
        while (p < end) {
            if (*p != '<') { p++; continue; }
            const char *skip = xml_skip_comment_or_pi(p, end);
            if (skip) { p = skip; continue; }
            if (p + 2 <= end && p[1] == '!') {
                const char *gt = xml_tag_end(p + 2, end);
                p = gt ? gt + 1 : end;
                continue;
            }
            if (p + 2 <= end && p[1] == '/') {
                const char *ns = p + 2, *ne = xml_tag_name_end(ns, end);
                const char *gt = xml_tag_end(ne, end);
                if ((size_t)(ne - ns) == 4 && !strncasecmp(ns, "menu", 4)) last_close = p;
                p = gt ? gt + 1 : end;
                continue;
            }
            if (p + 2 <= end && p[1] == '?') { p++; continue; }
            const char *ns = p + 1;
            if (ns >= end || !xml_is_name_char(*ns)) { p++; continue; }
            const char *ne = xml_tag_name_end(ns, end);
            const char *gt = xml_tag_end(ne, end);
            if (!gt) break;
            p = gt + 1;
        }
        if (last_close) pos = (size_t)(last_close - xml);
        if (pos == (size_t)-1) {
            p = xml;
            while (p < end) {
                if (*p != '<') { p++; continue; }
                const char *skip = xml_skip_comment_or_pi(p, end);
                if (skip) { p = skip; continue; }
                if (p + 2 <= end && (p[1] == '/' || p[1] == '!' || p[1] == '?')) { p++; continue; }
                const char *ns = p + 1;
                if (ns >= end || !xml_is_name_char(*ns)) { p++; continue; }
                const char *ne = xml_tag_name_end(ns, end);
                const char *gt = xml_tag_end(ne, end);
                if (!gt) break;
                if (!xml_tag_self_closing(p, gt)) {
                    char dummy[2];
                    if (xml_get_attr_ci(ne, (size_t)(gt - ne), "name", dummy, sizeof dummy)) {
                        const char *close = xml_find_matching_close(xml, len, (size_t)(gt + 1 - xml), ns, (size_t)(ne - ns));
                        const char *close_gt = close ? xml_tag_end(close + 2, end) : NULL;
                        if (close && close_gt) {
                            const char *r = close_gt + 1;
                            while (r < end) {
                                r = xml_skip_ws(r);
                                if (r >= end) break;
                                const char *skip = xml_skip_comment_or_pi(r, end);
                                if (skip) { r = skip; continue; }
                                break;
                            }
                            if (r >= end) pos = (size_t)(close - xml);
                        }
                    }
                }
                break;
            }
            if (pos == (size_t)-1) pos = len;
        }
    }
    int need_nl = (pos > 0 && xml[pos - 1] != '\n');
    size_t extra = (size_t)need_nl + 1;
    char *out = malloc(len + payload_len + extra + 1);
    if (!out) return NULL;
    memcpy(out, xml, pos);
    size_t off = pos;
    if (need_nl) out[off++] = '\n';
    memcpy(out + off, payload, payload_len);
    off += payload_len;
    out[off++] = '\n';
    memcpy(out + off, xml + pos, len - pos);
    off += len - pos;
    out[off] = 0;
    if (out_len) *out_len = off;
    return out;
}
#define FNV_MENU_GETXML 0x00a1c9b0u    // Menu::GetXML(name, 0) (cdecl): {length, text}
#define FNV_XML_INCLUDES 0x00a02d40u   // Tile::InsertIncludedFiles(file) (cdecl)
static char *fme_read_file_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long fl = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fl < 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)fl + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)fl, f);
    buf[got] = 0;
    fclose(f);
    if (out_len) *out_len = got;
    return buf;
}
static char *fme_read_prefab_loose(const char *rel, size_t *out_len) {
    char path[1700];
    snprintf(path, sizeof path, "%s/Data/menus/prefabs/%s", rt_game_dir, rel);
    char *buf = fme_read_file_all(path, out_len);
    if (buf) return buf;
    snprintf(path, sizeof path, "%s/Data/Menus/Prefabs/%s", rt_game_dir, rel);
    return fme_read_file_all(path, out_len);
}
static char *fme_read_prefab_via_game(CPU *c, const char *rel, size_t *out_len) {
    if (!c || !fx) return NULL;
    char relmenu[256];
    snprintf(relmenu, sizeof relmenu, "Data\\Menus\\Prefabs\\%s", rel);
    for (char *q = relmenu; *q; q++) if (*q == '/') *q = '\\';
    uint32_t gname = gstrdup(relmenu);
    if (!gname) return NULL;
    CPU saved = *c;
    uint32_t pga[2] = {gname, 0}, pfile = fx->call(FNV_MENU_GETXML, 2, pga);
    if (pfile) fx->call(FNV_XML_INCLUDES, 1, &pfile);
    *c = saved;
    uint32_t plen = pfile ? rds32(pfile) : 0, ptext = pfile ? rds32(pfile + 4) : 0;
    char *buf = NULL;
    if (plen && ptext) {
        buf = malloc((size_t)plen + 1);
        if (buf) {
            memcpy(buf, gp(ptext), plen);
            buf[plen] = 0;
            if (out_len) *out_len = plen;
        }
    }
    gfree(gname);
    return buf;
}
static char *fme_xml_expand_at(CPU *c, const char *xml, size_t len, const char *self_target, int depth, size_t *out_len, int *applied) {
    if (applied) *applied = 0;
    if (depth > 8) return NULL;
    int has_at = 0;
    for (int i = 0; i < nprefabs; i++) if (prefabs[i].menu[0] == '@') { has_at = 1; break; }
    if (!has_at) return NULL;
    char *cur = malloc(len + 1);
    if (!cur) return NULL;
    memcpy(cur, xml, len);
    cur[len] = 0;
    size_t cur_len = len;
    int changed = 0;

    if (self_target && self_target[0]) {
        for (int i = 0; i < nprefabs; i++) {
            if (strcasecmp(prefabs[i].menu, self_target)) continue;
            size_t got = 0;
            char *raw = fme_read_prefab_loose(prefabs[i].prefab, &got);
            if (!raw) continue;
            char selfbuf[320];
            snprintf(selfbuf, sizeof selfbuf, "@Prefabs/%s", prefabs[i].prefab);
            int sub_applied = 0;
            size_t exp_len = 0;
            char *expanded = fme_xml_expand_at(c, raw, got, selfbuf, depth + 1, &exp_len, &sub_applied);
            const char *src_buf = expanded ? expanded : raw;
            size_t src_len = expanded ? exp_len : got;
            size_t new_len = 0;
            char *next = fme_xml_inject_into(cur, cur_len, prefabs[i].elem, src_buf, src_len, &new_len);
            if (next) { free(cur); cur = next; cur_len = new_len; changed = 1; }
            free(expanded);
            free(raw);
        }
    }

    /* Step B: expand <include ... src="..."/> */
    size_t pos = 0;
    while (pos < cur_len) {
        if (cur[pos] != '<') { pos++; continue; }
        const char *skip = xml_skip_comment_or_pi(cur + pos, cur + cur_len);
        if (skip) { pos = (size_t)(skip - cur); continue; }
        if (pos + 2 <= cur_len && cur[pos + 1] == '!') {
            const char *gt = xml_tag_end(cur + pos + 2, cur + cur_len);
            pos = gt ? (size_t)(gt - cur) + 1 : cur_len;
            continue;
        }
        if (pos + 9 > cur_len || strncasecmp(cur + pos, "<include", 8) || xml_is_name_char((unsigned char)cur[pos + 8])) { pos++; continue; }
        const char *gt = xml_tag_end(cur + pos + 8, cur + cur_len);
        if (!gt) break;
        char src[512];
        if (!xml_get_attr_ci(cur + pos + 8, (size_t)(gt - (cur + pos + 8)), "src", src, sizeof src)) { pos = (size_t)(gt - cur) + 1; continue; }
        for (char *q = src; *q; q++) if (*q == '\\') *q = '/';
        char inc_target[600];
        const char *rel = src;
        if (!strncasecmp(src, "Prefabs/", 8)) { snprintf(inc_target, sizeof inc_target, "@%s", src); rel = src + 8; }
        else { snprintf(inc_target, sizeof inc_target, "@Prefabs/%s", src); rel = src; }
        size_t got = 0;
        char *inc_buf = fme_read_prefab_loose(rel, &got);
        if (!inc_buf) inc_buf = fme_read_prefab_via_game(c, rel, &got);
        char *expanded = NULL;
        size_t exp_len = 0;
        int sub_applied = 0;
        if (inc_buf) {
            expanded = fme_xml_expand_at(c, inc_buf, got, inc_target, depth + 1, &exp_len, &sub_applied);
        }
        int do_replace = sub_applied || (self_target != NULL);
        if (do_replace) {
            const char *rep = NULL; size_t rep_len = 0;
            if (expanded) { rep = expanded; rep_len = exp_len; }
            else if (inc_buf) { rep = inc_buf; rep_len = got; }
            if (rep) {
                size_t before = pos;
                size_t after = (size_t)(gt - cur) + 1;
                size_t new_len = cur_len - (after - before) + rep_len;
                char *next = malloc(new_len + 1);
                if (next) {
                    memcpy(next, cur, before);
                    memcpy(next + before, rep, rep_len);
                    memcpy(next + before + rep_len, cur + after, cur_len - after);
                    next[new_len] = 0;
                    free(cur);
                    cur = next; cur_len = new_len;
                    if (sub_applied) changed = 1;
                    pos = before + rep_len;
                    free(expanded);
                    free(inc_buf);
                    continue;
                }
            }
        }
        if (sub_applied) changed = 1;
        free(expanded);
        free(inc_buf);
        pos = (size_t)(gt - cur) + 1;
    }

    if (!changed && depth == 0 && !self_target) { free(cur); return NULL; }
    if (applied) *applied = changed;
    if (out_len) *out_len = cur_len;
    return cur;
}

// hooks.txt, Tile::ParseFile's entry (name, data, size; cdecl). When the game is about to read a menu's XML file, the
// prefabs listed for that menu are put inside it, before its closing tag, as UIO's include lines would: the menu's
// text is fetched the way the function would (Menu::GetXML, then the game's own includes), the prefab files are
// added, and the function is handed the result as its in-memory data.
static char *fme_xml_expand_remaining_includes(CPU *c, char *xml, size_t *len_io) {
    char *cur = xml;
    size_t cur_len = *len_io;
    size_t pos = 0;
    int expansions = 0;
    while (pos < cur_len) {
        if (cur[pos] != '<') { pos++; continue; }
        const char *skip = xml_skip_comment_or_pi(cur + pos, cur + cur_len);
        if (skip) { pos = (size_t)(skip - cur); continue; }
        if (pos + 2 <= cur_len && cur[pos + 1] == '!') {
            const char *gt = xml_tag_end(cur + pos + 2, cur + cur_len);
            pos = gt ? (size_t)(gt - cur) + 1 : cur_len;
            continue;
        }
        if (pos + 9 > cur_len || strncasecmp(cur + pos, "<include", 8) || xml_is_name_char((unsigned char)cur[pos + 8])) { pos++; continue; }
        const char *gt = xml_tag_end(cur + pos + 8, cur + cur_len);
        if (!gt) break;
        char src[512];
        if (!xml_get_attr_ci(cur + pos + 8, (size_t)(gt - (cur + pos + 8)), "src", src, sizeof src)) { pos = (size_t)(gt - cur) + 1; continue; }
        for (char *q = src; *q; q++) if (*q == '\\') *q = '/';
        const char *rel = !strncasecmp(src, "Prefabs/", 8) ? src + 8 : src;
        if (++expansions > 256) break;
        size_t got = 0;
        char *inc_buf = fme_read_prefab_loose(rel, &got);
        if (!inc_buf) inc_buf = fme_read_prefab_via_game(c, rel, &got);
        if (inc_buf) {
            size_t before = pos;
            size_t after = (size_t)(gt - cur) + 1;
            size_t new_len = cur_len - (after - before) + got;
            char *next = malloc(new_len + 1);
            if (next) {
                memcpy(next, cur, before);
                memcpy(next + before, inc_buf, got);
                memcpy(next + before + got, cur + after, cur_len - after);
                next[new_len] = 0;
                free(cur);
                cur = next; cur_len = new_len;
                pos = before;
                free(inc_buf);
                continue;
            }
            free(inc_buf);
        }
        pos = (size_t)(gt - cur) + 1;
    }
    *len_io = cur_len;
    return cur;
}

void fme_menu_xml(CPU *c) {
    uint32_t name = rds32(c->esp + 4);
    if (!name || rds32(c->esp + 8)) return;
    if (!fx) fx = fme_api();
    if (nprefabs < 0) prefabs_read();
    if (!nprefabs) return;
    static uint32_t held;
    if (held) {
        gfree(held);
        held = 0;
    }   // the last menu's text: parsed by now
    CPU saved = *c;
    uint32_t ga[2] = {name, 0}, file = fx->call(FNV_MENU_GETXML, 2, ga);
    uint32_t len = file ? rds32(file) : 0, text = file ? rds32(file + 4) : 0;
    if (!len || !text) { *c = saved; return; }
    *c = saved;
    const char *t = gp(text);
    // which menu this is: <menu name="...">
    const char *m = NULL;
    for (uint32_t i = 0; i + 5 < len; i++)
        if (t[i] == '<' && !strncasecmp(t + i, "<menu", 5)) {
            m = t + i;
            break;
        }
    const char *q = m ? memchr(m, '"', len - (size_t)(m - t)) : NULL;
    if (!q) { *c = saved; return; }
    char menu[64];
    size_t ml = 0;
    for (q++; q < t + len && *q != '"' && ml < 63; q++)
        menu[ml++] = *q;
    menu[ml] = 0;

    int has_at = 0;
    for (int i = 0; i < nprefabs; i++) if (prefabs[i].menu[0] == '@') { has_at = 1; break; }

    char *work = malloc((size_t)len + 1);
    if (!work) { *c = saved; return; }
    memcpy(work, t, len);
    work[len] = 0;
    size_t work_len = len;
    int at_applied = 0;

    if (has_at && strcasestr(work, "<include")) {
        size_t exp_len = 0;
        int applied = 0;
        char *expanded = fme_xml_expand_at(c, work, work_len, NULL, 0, &exp_len, &applied);
        if (expanded && applied) {
            free(work);
            work = expanded;
            work_len = exp_len;
            at_applied = 1;
        } else {
            free(expanded);
        }
    }

    if (at_applied) {
        work = fme_xml_expand_remaining_includes(c, work, &work_len);
        *c = saved;
    } else {
        if (file) fx->call(FNV_XML_INCLUDES, 1, &file);
        *c = saved;
        /* refresh from file after includes */
        uint32_t len2 = file ? rds32(file) : 0, text2 = file ? rds32(file + 4) : 0;
        if (len2 && text2) {
            char *w2 = malloc((size_t)len2 + 1);
            if (w2) { memcpy(w2, gp(text2), len2); w2[len2] = 0; free(work); work = w2; work_len = len2; }
        }
    }

    int n = 0;
    for (int i = 0; i < nprefabs; i++) {
        if (strcasecmp(prefabs[i].menu, menu)) continue;
        // Skip built-in MCM/MCM.xml if the menu already defines <_MCM> (e.g. MCM's own start_menu.xml).
        if (!strcasecmp(prefabs[i].prefab, "MCM/MCM.xml") && memmem(work, work_len, "<_MCM>", 6)) continue;
        size_t got = 0;
        char *raw = fme_read_prefab_loose(prefabs[i].prefab, &got);
        if (!raw) {
            fx->log("menu extension %s for %s: file not found", prefabs[i].prefab, menu);
            continue;
        }
        if ((uint64_t)work_len + (uint64_t)got + 17 > UINT32_MAX) {
            free(raw);
            continue;
        }

        char *expanded_prefab = NULL;
        size_t exp_len = 0;
        int sub_applied = 0;
        if (has_at) {
            char selfbuf[320];
            snprintf(selfbuf, sizeof selfbuf, "@Prefabs/%s", prefabs[i].prefab);
            expanded_prefab = fme_xml_expand_at(c, raw, got, selfbuf, 0, &exp_len, &sub_applied);
        }
        const char *src_buf = expanded_prefab ? expanded_prefab : raw;
        size_t src_len = expanded_prefab ? exp_len : got;
        char *expanded2 = NULL;
        if (!sub_applied && strcasestr(src_buf, "<include")) {
            size_t got2 = 0;
            expanded2 = fme_read_prefab_via_game(c, prefabs[i].prefab, &got2);
            if (expanded2) { src_buf = expanded2; src_len = got2; }
        }
        size_t new_len = 0;
        char *next = fme_xml_inject_into(work, work_len, prefabs[i].elem, src_buf, src_len, &new_len);
        if (next) {
            free(work);
            work = next;
            work_len = new_len;
            n++;
        }
        free(expanded2);
        free(expanded_prefab);
        free(raw);
    }

    if (at_applied || n > 0) {
        if (work_len > UINT32_MAX - 16) { free(work); return; }
        held = gcalloc(1, (uint32_t)work_len + 16);
        if (!held) { free(work); return; }
        char *o = gp(held);
        memcpy(o, work, work_len);
        wrs32(c->esp + 8, held);
        wrs32(c->esp + 0xc, (uint32_t)work_len);
        fx->log("menu extensions: %d prefabs added to %s (%s)", n, menu, (const char *)gp(name));
    }
    free(work);
}

// ---- the menu cursor over the HUD ----
// InterfaceManager: +0x28 the cursor's tile, +0x38 / +0x40 its position in screen pixels. With ToggleHUDCursor on,
// the frame hook runs the game's own cursor update (it shows the cursor and moves it with the mouse) while no menu
// is open, and the player's looking is switched off (PlayerCharacter +0x680, the disabled-controls bits; 2: looking).
#define FNV_IM_UPDATECURSOR 0x007118d0u   // InterfaceManager::UpdateCursor (thiscall)
#define FNV_IM_SETCURSOR 0x007151b0u      // InterfaceManager::SetCursorPos(x, y: fractions of the screen) (thiscall)
#define FNV_TILE_SETF 0x00a012d0u         // Tile::Set(trait, float, clear actions) (thiscall)
#define FNV_PLAYER_PTR 0x011dea3cu
static int hud_cursor, look_off;
static void hud_cursor_set(int on) {
    uint32_t im = rds32(FNV_INTERFACE), pc = rds32(FNV_PLAYER_PTR);
    if (!im) return;
    if (on && !hud_cursor && pc && !(rds32(pc + 0x680) & 2)) {
        wrs32(pc + 0x680, rds32(pc + 0x680) | 2);
        look_off = 1;
    }
    if (!on && hud_cursor) {
        if (look_off && pc) wrs32(pc + 0x680, rds32(pc + 0x680) & ~2u);
        look_off = 0;
        uint32_t tile = rds32(im + 0x28);
        if (tile && !menu_mode()) {
            float z = 0;
            uint32_t a[3] = {0xfa3, 0, 1};
            memcpy(&a[1], &z, 4);
            fx->call_this(FNV_TILE_SETF, tile, 3, a);
        }
    }
    hud_cursor = on;
}
static int c_hudcursor(const FMECall *c, double *r) {
    ARGS(1);
    if (HAS(0)) hud_cursor_set(a[0].u != 0);
    *r = hud_cursor;
    return 1;
}
static void hud_cursor_frame(void) {
    uint32_t im = rds32(FNV_INTERFACE);
    if (hud_cursor && im && !menu_mode()) fx->call_this(FNV_IM_UPDATECURSOR, im, 0, NULL);
}
uint32_t fme_find_setting(const char *name, int ini);   // fme_nvse_game.c
static void screen_size(float *w, float *h) {           // the game's own display size settings
    uint32_t sw = fme_find_setting("iSize W:Display", 1), sh = fme_find_setting("iSize H:Display", 1);
    *w = sw ? (float)(int32_t)rds32(sw + 4) : 0;
    *h = sh ? (float)(int32_t)rds32(sh + 4) : 0;
}
// Scripts work in the display size the game's settings give ("iSize W:Display"); the cursor's own numbers are in
// the renderer's pixels (InterfaceManager::GetRealScreenWidth), which differ when the picture is scaled up.
#define FNV_REAL_WIDTH 0x00706e50u
#define FNV_REAL_HEIGHT 0x00706e20u
static float real_size(uint32_t fn) {
    fx->call(fn, 0, NULL);
#ifdef MACBETH_HOST
    return (float)fme_x87_pop(rt_cpu());
#else
    CPU *cpu = rt_cpu();
    double v = cpu->st[cpu->top & 7];
    cpu->top = (cpu->top + 1) & 7;
    return (float)v;
#endif
}
static int c_getcursorpos(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t im = rds32(FNV_INTERFACE);
    float w, h;
    screen_size(&w, &h);
    if (!im || w <= 0 || h <= 0) return 1;
    int y = a[0].s[0] == 'Y' || a[0].s[0] == 'y';
    float real = real_size(y ? FNV_REAL_HEIGHT : FNV_REAL_WIDTH);
    *r = real > 0 ? rdsf(im + (y ? 0x40 : 0x38)) * (y ? h : w) / real : 0;
    if (fx->is_console())
        fx->console_print("GetCursorPos %c >> %g (screen %g, renderer %g)", y ? 'Y' : 'X', *r, y ? h : w, real);
    return 1;
}
static int c_setcursorpos(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t im = rds32(FNV_INTERFACE);
    float w, h;
    screen_size(&w, &h);
    if (!im || w <= 0 || h <= 0) return 1;
    float fx_ = a[0].f / w, fy = a[1].f / h;
    uint32_t sa[2];
    memcpy(&sa[0], &fx_, 4);
    memcpy(&sa[1], &fy, 4);
    fx->call_this(FNV_IM_SETCURSOR, im, 2, sa);
    // the game's own setter leaves the numbers a little off what was asked (1188 read back as 1195.5); JIP writes
    // them itself, so what GetCursorPos reads back is what was set
    float rw = real_size(FNV_REAL_WIDTH), rh = real_size(FNV_REAL_HEIGHT);
    if (rw > 0 && rh > 0) {
        wrsf(im + 0x38, a[0].f * rw / w);
        wrsf(im + 0x40, a[1].f * rh / h);
    }
    *r = 1;
    return 1;
}
// GetDistance3D / GetDistance2D target: between the calling reference and the target; FLT_MAX when either is missing
// or they aren't in the same cell or worldspace (TESObjectREFR: position +0x30, cell +0x40; a cell's worldspace +0xc0)
static int refr_ok(uint32_t f) {
    return f && rds8(f + 4) >= 58 && rds8(f + 4) <= 64;
}
static int distance(const FMECall *c, double *r, int flat) {
    ARGS(1);
    *r = 3.402823466e+38;
    uint32_t a0 = c->this_obj, b0 = a[0].u;
    if (!refr_ok(a0) || !refr_ok(b0) || a0 == b0) return 1;   // to itself: FLT_MAX too (as on Windows)
    uint32_t ca = rds32(a0 + 0x40), cb = rds32(b0 + 0x40);
    if (!ca || !cb) return 1;
    if (ca != cb && (!rds32(ca + 0xc0) || rds32(ca + 0xc0) != rds32(cb + 0xc0))) return 1;
    double dx = rdsf(a0 + 0x30) - rdsf(b0 + 0x30), dy = rdsf(a0 + 0x34) - rdsf(b0 + 0x34),
           dz = flat ? 0 : rdsf(a0 + 0x38) - rdsf(b0 + 0x38);
    *r = sqrt(dx * dx + dy * dy + dz * dz);
    return 1;
}
static int c_distance3d(const FMECall *c, double *r) {
    return distance(c, r, 0);
}
static int c_distance2d(const FMECall *c, double *r) {
    return distance(c, r, 1);
}
// GetMaxOf / GetMinOf: of the numbers given (two, and up to three more)
static int minmax(const FMECall *c, double *r, int max) {
    ARGS(5);
    double v = a[0].f;
    for (int i = 1; i < 5; i++)
        if (a[i].type != FME_PARAM_ABSENT && (max ? a[i].f > v : a[i].f < v)) v = a[i].f;
    *r = v;
    return 1;
}
static int c_maxof(const FMECall *c, double *r) {
    return minmax(c, r, 1);
}
static int c_minof(const FMECall *c, double *r) {
    return minmax(c, r, 0);
}
static int c_timemult(const FMECall *c, double *r) {
    (void)c;
    *r = rdsf(0x011ac3a0u);
    return 1;
}   // BSTimer's global time multiplier
// ---- effects, ammunition, armor and other form data (answers checked against the Windows game: reference run 9) ----
#include <ctype.h>
static uint32_t effect_item(uint32_t item, int idx);
uint32_t fme_component(uint32_t form, const char *cls);
static uint8_t mod2(const FMECall *c) {
    return c->script ? (uint8_t)(rds32(c->script + 0xc) >> 24) : 0xff;
}
static void ret_fid(double *r, uint32_t form) {
    uint32_t id = form ? rds32(form + 0xc) : 0;
    *r = 0;
    memcpy(r, &id, 4);
}
static int c_numeffects(const FMECall *c, double *r) {
    ARGS(1);
    int n = 0;
    while (effect_item(a[0].u, n))
        n++;
    *r = n;
    return 1;
}
static int c_ntheffectbase(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = effect_item(a[0].u, (int)a[1].u);
    ret_fid(r, e ? rds32(e + 0x14) : 0);
    return 1;
}   // EffectItem +0x14: its EffectSetting
static uint32_t base_effect(uint32_t f) {
    return f && rds8(f + 4) == 16 ? f : 0;
}   // MGEF
// EffectSetting: flags +0x58, archetype +0x98, actor value +0x9c (given only for a value modifier)
static int c_basearchetype(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t e = base_effect(a[0].u);
    *r = e ? (int32_t)rds32(e + 0x98) : -1;
    return 1;
}
static int c_baseeffectav(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t e = base_effect(a[0].u);
    *r = e && rds32(e + 0x98) == 0 ? (int32_t)rds32(e + 0x9c) : -1;
    return 1;
}
static int c_baseeffectflag(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = base_effect(a[0].u);
    *r = e && a[1].u < 32 ? (rds32(e + 0x58) >> a[1].u) & 1 : 0;
    return 1;
}
static int c_effectflag(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[0].u;
    *r = f && rds8(f + 4) == 47 && a[1].u < 8 ? (rds8(f + 0xbc) >> a[1].u) & 1 : 0;
    return 1;
}   // an ingestible's flags
// TESAmmo: clip rounds +0x84, speed +0xa8, projectiles per shot +0xb0, consumed percentage +0xc0, its effects a list at +0xd4
// (traits as documented: 0 speed, 1 projectiles per shot, 2 ammo consumed percent, 3 clip rounds)
static uint32_t ammo_of(uint32_t f) {
    return f && rds8(f + 4) == 41 ? f : 0;
}
static int c_ammotrait(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = ammo_of(a[0].u);
    if (!f) return 1;
    switch (a[1].u) {
    case 0: *r = rdsf(f + 0xa8); break;
    case 1: *r = rds32(f + 0xb0); break;
    case 2: *r = rdsf(f + 0xc0); break;
    case 3: *r = rds8(f + 0x84); break;
    }
    return 1;
}
static uint32_t ammo_effect(uint32_t f, int idx) {
    for (uint32_t n = f ? f + 0xd4 : 0; n; n = rds32(n + 4))
        if (rds32(n) && idx-- == 0) return rds32(n);
    return 0;
}
static int c_numammoeffects(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = ammo_of(a[0].u);
    int n = 0;
    while (f && ammo_effect(f, n))
        n++;
    *r = n;
    return 1;
}
static int c_nthammoeffect(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = ammo_of(a[0].u);
    ret_fid(r, f ? ammo_effect(f, (int)a[1].u) : 0);
    return 1;
}
static int c_ammoeffecttrait(const FMECall *c, double *r) {   // TESAmmoEffect: type +0x24, operation +0x28, value +0x2c
    ARGS(2);
    uint32_t f = a[0].u;
    if (!f || rds8(f + 4) != 0x72) return 1;
    *r = a[1].u == 0 ? rds32(f + 0x24) : a[1].u == 1 ? rds32(f + 0x28) : a[1].u == 2 ? rdsf(f + 0x2c) : 0;
    return 1;
}
int fme_ui_loaded(const char *path);
const char *fme_ui_string(const char *path);   // fme_nvse_ui.c
static int c_componentloaded(const FMECall *c, double *r) {
    ARGS(1);
    *r = fme_ui_loaded(a[0].s);
    return 1;
}
// ClickMenuButton "tile path" [times]: the menu told its tile was clicked, as a mouse click would (Menu::HandleClick,
// the menu's 4th virtual: tile id, tile). "Menu#7" gives a tile id alone, with no tile. Only in menu mode; 1 when a
// menu got the click.
static int click_menu_tile_path(const char *path_in, uint32_t times) {
    if (!menu_mode() || !times) return 0;
    uint32_t tile = 0, menu = 0;
    char path[256];
    snprintf(path, sizeof path, "%s", path_in);
    int32_t id = -1;
    char *hash = strchr(path, '#');
    if (hash) {
        id = atoi(hash + 1);
        if (id >= 0) {
            *hash = 0;
            uint32_t menu_tile = ui_tile(path);
            menu = menu_tile ? fx->call_this(FNV_TILE_MENU, menu_tile, 0, NULL) : 0;
        }
    } else {
        tile = ui_tile(path);
        if (!tile) return 0;
        menu = fx->call_this(FNV_TILE_MENU, tile, 0, NULL);
        uint32_t g = gstrdup("id"), trait = fx->call(FNV_TILE_TRAIT, 1, &g);
        gfree(g);
        uint32_t v = fx->call_this(0x00a00f30u /* Tile::GetValue(trait) */, tile, 1, &trait);
        if (v) id = (int32_t)rdsf(v + 8);
    }
    if (!menu) return 0;
    // a list entry is only taken when the pointer is over it (the menu keeps the entry under the pointer); tests run
    // without a mouse say so first, as the pointer would (the menu's 5th virtual)
    static int hovers = -1;
    if (hovers < 0) hovers = getenv("FME_CLICK_HOVERS") != NULL;
    while (times--) {
        uint32_t args[2] = {(uint32_t)id, tile};
        if (hovers && tile) fx->call_this(rds32(rds32(menu) + 0x10), menu, 2, args);
        fx->call_this(rds32(rds32(menu) + 0xc), menu, 2, args);
    }
    return 1;
}
static int c_clickmenubutton(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t times = HAS(1) ? a[1].u : 1;
    if (click_menu_tile_path(a[0].s, times)) *r = 1;
    return 1;
}
static int c_click_menu_tile(const FMECall *c, double *r) {
    ARGS(1);
    if (click_menu_tile_path(a[0].s, 1)) *r = 1;
    return 1;
}
static int c_getuistring(const FMECall *c, double *r) {
    ARGS(1);
    *r = fme_str_new(fme_ui_string(a[0].s), mod2(c));
    return 1;
}
const char *fme_form_name(uint32_t form);
static int c_lngetname(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u ? a[0].u : c->this_obj;
    if (refr_ok(f)) f = rds32(f + 0x20);
    *r = fme_str_new(f ? fme_form_name(f) : "", mod2(c));
    return 1;
}
static int c_dimensions(const FMECall *c,
                        double *r) {   // the base object's bounds (TESBoundObject +0x24: two corners, 16-bit)
    ARGS(1);
    uint32_t f = refr_ok(c->this_obj) ? rds32(c->this_obj + 0x20) : 0;
    if (!f) return 1;
    int ax = toupper((unsigned char)a[0].s[0]) - 'X';
    if (ax < 0 || ax > 2) return 1;
    *r = (int16_t)rds16(f + 0x2a + 2 * ax) - (int16_t)rds16(f + 0x24 + 2 * ax);
    return 1;
}
static int c_pickupsound(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u;
    if (refr_ok(f)) f = rds32(f + 0x20);
    uint32_t p = f ? fme_component(f, "BGSPickupPutdownSounds") : 0;
    ret_fid(r, p ? rds32(p + 4) : 0);
    return 1;
}
// HasScriptBlock event [base]: whether the script (the given script, the given object's, or the calling reference's) has a block
// of that type. A compiled block starts with opcode 0x10, whose data begins with the block's type; 0x1c is a reference prefix.
static int c_hasscriptblock(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = HAS(1) && a[1].u ? a[1].u : c->this_obj;
    if (!f) return 1;
    if (refr_ok(f)) f = rds32(f + 0x20);
    if (f && rds8(f + 4) != 17) {
        uint32_t sc = fme_component(f, "TESScriptableForm");
        f = sc ? rds32(sc + 4) : 0;
    }
    uint32_t d = f ? rds32(f + 0x30) : 0, len = f ? rds32(f + 0x20) : 0;
    if (!d) return 1;
    for (uint32_t pos = 4; pos + 4 <= len;) {
        uint32_t op = rds16(d + pos), n = rds16(d + pos + 2);
        if (op == 0x1c) {
            pos += 4;
            continue;
        }
        if (op == 0x10 && n >= 2 && rds16(d + pos + 4) == (a[0].u & 0xffff)) {
            *r = 1;
            return 1;
        }
        pos += 4 + n;
    }
    return 1;
}
// HasScriptCommand opcode [script or form] [event id] (NVSE, documented: "true if the specified script at any point calls
// the specified command"; with an event id, only inside blocks of that type). Read off the compiled script: a line's own
// opcode. As the Windows game answered, commands inside expressions and commands called on a reference (ref.Command) do
// not count.
static int line_calls(uint32_t d, uint32_t n, uint32_t op, uint32_t want) {
    (void)d;
    (void)n;
    return op == want;   // a command used inside an if / set expression does not count on Windows
}
static int c_hasscriptcommand(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t want = a[0].u & 0xffff, f = HAS(1) && a[1].u ? a[1].u : c->this_obj;
    if (!f) return 1;
    if (refr_ok(f)) f = rds32(f + 0x20);
    if (f && rds8(f + 4) != 17) {
        uint32_t sc = fme_component(f, "TESScriptableForm");
        f = sc ? rds32(sc + 4) : 0;
    }
    uint32_t d = f ? rds32(f + 0x30) : 0, len = f ? rds32(f + 0x20) : 0;
    if (!d) return 1;
    int any = !HAS(2), in_block = 0;
    for (uint32_t pos = 4; pos + 4 <= len;) {
        uint32_t op = rds16(d + pos), n = rds16(d + pos + 2);
        if (op == 0x1c) {
            pos += 4;
            if (pos + 4 <= len) pos += 4 + rds16(d + pos + 2);
            continue;
        }   // a command called on a reference (ref.Command) does not count on Windows: skipped whole
        if (op == 0x10)
            in_block = n >= 2 && rds16(d + pos + 4) == (a[2].u & 0xffff);
        else if (op == 0x11)
            in_block = 0;
        else if ((any || in_block) && pos + 4 + n <= len && line_calls(d + pos + 4, n, op, want)) {
            if (getenv("FME_TRACE_HSC")) {
                char hx[200];
                int o = 0;
                for (uint32_t k = pos >= 12 ? pos - 12 : 0; k < pos + 4 + n && o < 190; k++)
                    o += snprintf(hx + o, sizeof hx - (size_t)o, "%02x ", rds8(d + k));
                fx->log("HasScriptCommand %04x: found at %u of %u (12 bytes before, then the line): %s", want, pos, len,
                        hx);
            }
            *r = 1;
            return 1;
        }
        pos += 4 + n;
    }
    return 1;
}
// GetObjectiveText quest objective: TESQuest's objectives at +0x4c (a list); an objective's number at +4, its text (BSString) at +8
static int c_objectivetext(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t q = a[0].u;
    const char *t = "";
    if (q && rds8(q + 4) == 0x47)
        for (uint32_t n = q + 0x4c; n; n = rds32(n + 4)) {
            uint32_t o = rds32(n);
            if (o && rds32(o + 4) == a[1].u) {
                uint32_t sp = rds32(o + 8);
                if (sp) t = (const char *)gp(sp);
                break;
            }
        }
    *r = fme_str_new(t, mod2(c));
    return 1;
}
// GetHardcoreTracking / ToggleHardcoreTracking: on Windows the value read back is 1 while the build-up is suspended
// (after "ToggleHardcoreTracking 0") and 0 while it runs (reference run 12).
int fme_hardcore_suspended;
static int c_gethctracking(const FMECall *c, double *r) {
    *r = fme_hardcore_suspended;
    return 1;
}
static int c_togglehctracking(const FMECall *c, double *r) {
    ARGS(1);
    fme_hardcore_suspended = a[0].u == 0;
    return 1;
}
// PlayerCharacter::UpdateHardcoreMode (0x969c30, entry): while suspended nothing is added to hunger, thirst and sleep, and the
// player's "reset the timers" byte (+0xe39) is kept set, so the suspended time isn't added in one piece afterwards.
int fme_hardcore_hook(CPU *c) {
    if (!fme_hardcore_suspended) return 0;
    *(uint8_t *)gp(c->ecx + 0xe39) = 1;
    return 1;
}
// GetAutoMove: the player's auto-move byte (+0x652), which the Auto Move control flips
static int c_getautomove(const FMECall *c, double *r) {
    uint32_t pl = rds32(FNV_PLAYER_PTR);
    *r = pl ? rds8(pl + 0x652) != 0 : 0;
    return 1;
}
// GetActiveQuest: the player's current quest (PlayerCharacter +0x6b8). GetBodyPartData base: the actor base's own
// GetBodyPartData (TESActorBase's virtual 96; an NPC gives the default data, a creature its own).
static int c_activequest(const FMECall *c, double *r) {
    uint32_t pl = rds32(FNV_PLAYER_PTR);
    *r = 0;
    ret_fid(r, pl ? rds32(pl + 0x6b8) : 0);
    return 1;
}
// FailQuest quest: the game's own TESQuest::SetFailed(true) (0x60caf0, thiscall), as JIP LN NVSE calls it
#define FNV_QUEST_SET_FAILED 0x0060caf0u
static int c_failquest(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t q = a[0].u, one = 1;
    if (q && rds8(q + 4) == 0x47) fx->call_this(FNV_QUEST_SET_FAILED, q, 1, &one);
    return 1;
}
static int c_bodypartdata(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u;
    if (refr_ok(f)) f = rds32(f + 0x20);
    if (!f || (rds8(f + 4) != 0x2a && rds8(f + 4) != 0x2b)) return 1;
    ret_fid(r, fx->call_this(rds32(rds32(f) + 96 * 4), f, 0, NULL));
    return 1;
}
// GetContainerOpenSound / GetContainerCloseSound [container]: TESObjectCONT's two sounds (+0x8c, +0x90)
static int cont_sound(const FMECall *c, double *r, uint32_t off) {
    ARGS(1);
    uint32_t f = a[0].u ? a[0].u : c->this_obj;
    if (refr_ok(f)) f = rds32(f + 0x20);
    ret_fid(r, f && rds8(f + 4) == 0x1b ? rds32(f + off) : 0);
    return 1;
}
static int c_contopensound(const FMECall *c, double *r) {
    return cont_sound(c, r, 0x8c);
}
static int c_contclosesound(const FMECall *c, double *r) {
    return cont_sound(c, r, 0x90);
}
// GetInvRefsForItem item (NVSE): an array of inventory references, one per stack of the item the calling reference
// carries; empty when it has none. GetWeaponRefModFlags (JIP): the calling weapon reference's mod flags.
int fme_inv_refs_for_item(uint32_t owner, uint32_t item, uint32_t *out, int max);
int fme_weapon_ref_modflags(uint32_t ref);
static int c_weaponrefmodflags(const FMECall *c, double *r) {
    *r = c->this_obj ? fme_weapon_ref_modflags(c->this_obj) : 0;
    return 1;
}
// GetAllItems [type] [no non-playable] [no quest items] [no equipped]: an array of the base forms the calling reference carries
#include "fme_arrays.h"
int fme_all_items(uint32_t ref, uint32_t *out, int max, int type, int no_nonplayable, int no_quest, int no_equipped);
// GetCurrentQuestObjectiveTeleportLinks (NVSE; behaviour read from xNVSE's source, written here independently): for
// each target of the player's current quest objective, an array of the doors on the way to it (in order) followed by
// the target itself; an array of those. The game's own PlayerCharacter function 0x952ba0 gives the target list; a
// target's reference is at +0xc, its teleport links a BSSimpleArray at +0x20 (data +4, count +8; 16 bytes each, the door first).
static int c_objectivelinks(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t pl = rds32(FNV_PLAYER_PTR), list = pl ? fx->call_this(0x00952ba0u, pl, 0, NULL) : 0;
    for (uint32_t node = list; node; node = rds32(node + 4)) {
        uint32_t t = rds32(node);
        if (!t && node == list) continue;
        uint32_t sub = fme_arr_new(ARR_ARRAY, mod2(c));
        Val sv = {.type = V_ARR, .arr = sub};
        fme_arr_push(id, &sv);
        if (!t) continue;
        uint32_t data = rds32(t + 0x24), n = rds32(t + 0x28);
        for (uint32_t i = 0; data && i < n && i < 256; i++) {
            uint32_t door = rds32(data + 16 * i);
            if (door) {
                Val v = {.type = V_FORM, .form = rds32(door + 0xc)};
                fme_arr_push(sub, &v);
            }
        }
        uint32_t target = rds32(t + 0xc);
        if (target) {
            Val v = {.type = V_FORM, .form = rds32(target + 0xc)};
            fme_arr_push(sub, &v);
        }
    }
    return 1;
}
static int c_getallitems(const FMECall *c, double *r) {
    ARGS(5);
    static uint32_t ids[4096];
    int n = fme_all_items(c->this_obj, ids, 4096, HAS(0) ? (int)a[0].u : 0, HAS(1) && a[1].u, HAS(2) && a[2].u,
                          HAS(3) && a[3].u);
    if (!n) return 1;   // nothing to list: no array at all, as on Windows (ar_Size of the result is -1)
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    for (int i = 0; i < n; i++) {
        Val v = {.type = V_FORM, .form = ids[i]};
        fme_arr_push(id, &v);
    }
    return 1;
}
// GetAllItemRefs [type] [no non-playable] [no quest items] [no equipped] (JIP): like GetAllItems, but an inventory
// reference per stack (seen on Windows: 10 references for 8 weapons, three of them the 9mm pistol's stacks)
int fme_invref_worn(uint32_t ref_id);
static int c_getallitemrefs(const FMECall *c, double *r) {
    ARGS(5);
    static uint32_t items[4096], refs[512];
    int n = fme_all_items(c->this_obj, items, 4096, HAS(0) ? (int)a[0].u : 0, HAS(1) && a[1].u, HAS(2) && a[2].u, 0),
        made = 0;
    uint32_t id = 0;
    for (int i = 0; i < n; i++) {
        int k = fme_inv_refs_for_item(c->this_obj, fx->lookup_form(items[i]), refs, 512);
        for (int j = 0; j < k; j++) {
            if (HAS(3) && a[3].u && fme_invref_worn(refs[j])) continue;
            if (!made++) {
                id = fme_arr_new(ARR_ARRAY, mod2(c));
                *r = id;
            }
            Val v = {.type = V_FORM, .form = refs[j]};
            fme_arr_push(id, &v);
        }
    }
    return 1;
}
static int c_invrefsforitem(const FMECall *c, double *r) {
    ARGS(1);
    static uint32_t ids[512];
    int n = fme_inv_refs_for_item(c->this_obj, HAS(0) ? a[0].u : 0, ids, 512);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    for (int i = 0; i < n; i++) {
        Val v = {.type = V_FORM, .form = ids[i]};
        fme_arr_push(id, &v);
    }
    return 1;
}
// The Mod Configuration Menu's plugin (MCM.dll): GetMCMFloat / SetMCMFloat / SetMCMString element index trait [value].
// Which UI value an (element, index) pair names was read off MCM's own log on Windows (mcm.log names the path of a value
// it can't find; reference run 22): 0 the MCM root, 1 MCM_Options (index 0) or its Option<index>, 2 MCM_Scale,
// 3 MCM_List / Item<index>, 4 MCM_Trigger, 5 MCM_ModList / Mod<index>, 9 MCM_Info, 15 MCM_Input, 17 MCM_Images;
// MCM's mod list entries are Mod1..Mod23 with the sub-menu entries SubMenu1..SubMenu10 for items 24..33.
// The path builders and return values here mirror upstream/recomp/host/script_ext.c's build_mcm_path + handlers (the
// shim MCM 1.5 was first made to work against): an element number outside that table names no value at all, and a
// value that doesn't exist is created only when the tile exists and the trait name is valid (fme_ui_put_*).
int fme_format(char *out, size_t n, const char *fmt, const FMEArg *args, int nargs);
int fme_ui_get_float(const char *path, double *out);
int fme_ui_put_float(const char *path, float f);
int fme_ui_put_string(const char *path, const char *t);
// 0 when the (element, index) pair names no value (unknown element, or an empty trait): nothing is read or written.
// The element and index are signed, as the legacy shim's int32_t parameters are.
static int mcm_path(char *out, size_t n, uint32_t el, uint32_t idx, const char *trait) {
    const char *t = trait ? trait : "";
    int32_t menu = (int32_t)el, item = (int32_t)idx;
    while (*t == '/')
        t++;
    if (!*t) return 0;
    switch (menu) {
    case 0: snprintf(out, n, "StartMenu/MCM/%s", t); return 1;
    case 1:
        if (item > 0) snprintf(out, n, "StartMenu/MCM/MCM_Options/Option%d/%s", (int)item, t);
        else snprintf(out, n, "StartMenu/MCM/MCM_Options/%s", t);
        return 1;
    case 2: snprintf(out, n, "StartMenu/MCM/MCM_Scale/%s", t); return 1;
    case 3:
        if (item > 0) snprintf(out, n, "StartMenu/MCM/MCM_List/Item%d/%s", (int)item, t);
        else snprintf(out, n, "StartMenu/MCM/MCM_List/%s", t);
        return 1;
    case 4: snprintf(out, n, "StartMenu/MCM/MCM_Trigger/%s", t); return 1;
    case 5:
        if (item >= 24 && item <= 33)
            snprintf(out, n, "StartMenu/MCM/MCM_ModList/SubMenu%d/%s", (int)(item - 23), t);
        else if (item >= 1 && item <= 23)
            snprintf(out, n, "StartMenu/MCM/MCM_ModList/Mod%d/%s", (int)item, t);
        else
            snprintf(out, n, "StartMenu/MCM/MCM_ModList/%s", t);
        return 1;
    case 9: snprintf(out, n, "StartMenu/MCM/MCM_Info/%s", t); return 1;
    case 15: snprintf(out, n, "StartMenu/MCM/MCM_Input/%s", t); return 1;
    case 17: snprintf(out, n, "StartMenu/MCM/MCM_Images/%s", t); return 1;
    default: return 0;
    }
}
static int c_getmcmfloat(const FMECall *c, double *r) {
    ARGS(3);
    char p[400];
    double v = 0;
    if (mcm_path(p, sizeof p, a[0].u, a[1].u, a[2].s) && fme_ui_get_float(p, &v)) *r = v;
    return 1;
}
// 1 when the value was written, 0 when the menu tile or the trait name is not there, as on Windows.
static int c_setmcmfloat(const FMECall *c, double *r) {
    ARGS(4);
    char p[400];
    if (mcm_path(p, sizeof p, a[0].u, a[1].u, a[2].s) && fme_ui_put_float(p, HAS(3) ? (float)a[3].f : 0)) *r = 1;
    return 1;
}
static int c_setmcmstring(const FMECall *c, double *r) {
    ARGS(22);
    int given = 4;
    while (given < 22 && HAS(given))
        given++;   // the command table here holds 22 parameters: 18 of the 20 format arguments
    char p[400], text[2048];
    fme_format(text, sizeof text, a[3].s, a + 4, given - 4);
    if (mcm_path(p, sizeof p, a[0].u, a[1].u, a[2].s) && fme_ui_put_string(p, text)) *r = 1;
    return 1;
}
// MCM's commands over ranges and for its mod list, as the Windows game showed:
// SetMCMFloatMass / SetMCMStringMass element first last trait value: SetMCMFloat / SetMCMString for first..last
// (at most 256 entries per call), 1 when any of them was written.
// SetMCMModList n enable modIndex modIndex2 form: Mod<n>'s _enable, _modIndex, _modIndex2 and its text, the form's name
// (SubMenu<n-23> for n 24..33); only n 1..33 does anything, and a form of 0 leaves the text alone.
// GetMCMListWidth 1 n: the width of Mod<n>'s text; 2 n: of SubMenu<n>'s text; anything else 0.
static int c_setmcmfloatmass(const FMECall *c, double *r) {
    ARGS(5);
    char p[400];
    int32_t first = (int32_t)a[1].u, last = (int32_t)a[2].u;
    int applied = 0;
    if (last >= first && last - first <= 256) {
        for (int32_t i = first; i <= last; i++)
            if (mcm_path(p, sizeof p, a[0].u, (uint32_t)i, a[3].s))
                applied |= fme_ui_put_float(p, HAS(4) ? (float)a[4].f : 0);
    }
    if (applied) *r = 1;
    return 1;
}
static int c_setmcmstringmass(const FMECall *c, double *r) {
    ARGS(22);
    int given = 5;
    while (given < 22 && HAS(given))
        given++;
    char p[400], text[2048];
    fme_format(text, sizeof text, a[4].s, a + 5, given - 5);
    int32_t first = (int32_t)a[1].u, last = (int32_t)a[2].u;
    int applied = 0;
    if (last >= first && last - first <= 256) {
        for (int32_t i = first; i <= last; i++)
            if (mcm_path(p, sizeof p, a[0].u, (uint32_t)i, a[3].s))
                applied |= fme_ui_put_string(p, text);
    }
    if (applied) *r = 1;
    return 1;
}
static int c_setmcmmodlist(const FMECall *c, double *r) {
    ARGS(5);
    char prefix[80], title[128], p[192];
    uint32_t n = a[0].u;
    // modIndex, modIndex2 and the item are optional in the table ("01018181bd", as script_ext.c's
    // p_mcm_mod_list has them: slot int, enable int, then three optional parameters), so a script may
    // give just the slot and the enable flag. Read them through HAS() so an absent one is 0, not garbage.
    int32_t enable = (int32_t)a[1].u;
    int32_t mod_idx = HAS(2) ? (int32_t)a[2].u : 0;
    int32_t mod_idx2 = HAS(3) ? (int32_t)a[3].u : 0;
    if (!((n >= 1 && n <= 23) || (n >= 24 && n <= 33))) return 1;
    if (n <= 23) {
        snprintf(prefix, sizeof prefix, "StartMenu/MCM/MCM_ModList/Mod%u/", n);
        snprintf(title, sizeof title, "StartMenu/MCM/MCM_ModTitle/Title%u/string", n);
    } else {
        snprintf(prefix, sizeof prefix, "StartMenu/MCM/MCM_ModList/SubMenu%u/", n - 23);
        snprintf(title, sizeof title, "StartMenu/MCM/MCM_ModTitle/SubTitle%u/string", n - 23);
    }
    snprintf(p, sizeof p, "%s_enable", prefix);
    fme_ui_put_float(p, (float)enable);
    snprintf(p, sizeof p, "%s_modIndex", prefix);
    fme_ui_put_float(p, (float)mod_idx);
    snprintf(p, sizeof p, "%s_modIndex2", prefix);
    fme_ui_put_float(p, (float)mod_idx2);
    if (HAS(4) && a[4].u) {   // no form: the entry's text is left as it is, not blanked
        const char *name = fme_form_name(a[4].u);
        if (!name) name = "";
        snprintf(p, sizeof p, "%stext/string", prefix);
        fme_ui_put_string(p, name);
        fme_ui_put_string(title, name);
        if (getenv("FME_TRACE_MCM")) {   // FME_TRACE_MCM=1: what MCM 1.5's list build asked for, per write
            static uint32_t said;
            if (said++ < 64u)
                fx->log("SetMCMModList slot=%u enable=%d modIndex=%d modIndex2=%d form=%08X name=%s", n, enable, mod_idx,
                        mod_idx2, a[4].u, name);
        }
    } else if (getenv("FME_TRACE_MCM")) {   // the flags-only form of the call, which MCM 1.5 uses to disable
        static uint32_t said;
        if (said++ < 64u)
            fx->log("SetMCMModList slot=%u enable=%d modIndex=%d modIndex2=%d form=0 (no item)", n, enable, mod_idx,
                    mod_idx2);
    }
    return 1;
}
static int c_getmcmlistwidth(const FMECall *c, double *r) {
    ARGS(2);
    char p[128];
    double v = 0;
    if (a[1].u == 0) return 1;
    if (a[0].u == 1) snprintf(p, sizeof p, "StartMenu/MCM/MCM_ModList/Mod%u/text/width", a[1].u);
    else if (a[0].u == 2) snprintf(p, sizeof p, "StartMenu/MCM/MCM_ModList/SubMenu%u/text/width", a[1].u);
    else return 1;
    if (fme_ui_get_float(p, &v)) *r = v;
    return 1;
}

// MessageExAlt seconds "icon|[$sound|]text" args... (JIP, as documented): a corner message shown for that long, with an
// icon (a texture path) and optionally a sound (a Sound's editor id after $). "#0".."#6" stand for default icons whose
// paths the documentation lists in a table not at hand: shown without an icon for now.
void fme_corner_message_ex(const char *text, const char *icon, const char *sound, float secs);
static int c_messageexalt(const FMECall *c, double *r) {
    ARGS(22);
    int given = 2;
    while (given < 22 && HAS(given))
        given++;
    char text[2048];
    fme_format(text, sizeof text, a[1].s, a + 2, given - 2);
    char *icon = NULL, *sound = NULL, *msg = text, *bar = strchr(text, '|');
    if (bar) {
        *bar = 0;
        icon = text;
        msg = bar + 1;
        if (msg[0] == '$') {
            char *b2 = strchr(msg, '|');
            if (b2) {
                *b2 = 0;
                sound = msg + 1;
                msg = b2 + 1;
            }
        }
    }
    if (icon && icon[0] == '#') icon = NULL;
    fme_corner_message_ex(msg, icon, sound, HAS(0) ? a[0].f : 2.0f);
    return 1;
}
// IsInKillCam (JIP; documented, the test read from its source): the VATS state's mode (0x11f2250 +8, what GetVATSMode
// returns) is 4 and the player's kill cam timer (PlayerCharacter +0xe18, a float) is above 0.
static int c_isinkillcam(const FMECall *c, double *r) {
    (void)c;
    uint32_t pl = rds32(FNV_PLAYER_PTR);
    *r = pl && rds32(0x011f2250u + 8) == 4 && rdsf(pl + 0xe18) > 0;
    return 1;
}
// DeactivateAllHighlightsAlt (JohnnyGuitar): what the console's DeactivateAllHighlights does, usable from scripts; needs a
// calling reference, which does not matter to the result (documented). The same three calls on the interface manager.
static int c_deactivatehighlights(const FMECall *c, double *r) {
    ARGS(1);
    if (!c->this_obj || !fx->call_this(rds32(rds32(c->this_obj) + 0x1d0), c->this_obj, 0, NULL))
        return 1;   // as the console command: a reference with its 3D loaded
    uint32_t im = fx->call(0x00705910u, 0, NULL), z3[3] = {0, 0, 0};
    if (!im) return 1;
    fx->call_this(0x00800ac0u, im, 3, z3);
    fx->call_this(0x00800ed0u, im, 0, NULL);
    uint32_t tmp = fx->alloc(4);
    wrs32(tmp, 0);
    fx->call_this(0x0044ac20u, im, 1, &tmp);
    fx->free(tmp);
    *r = 1;
    return 1;
}
// IsCrimeOrEnemy (JohnnyGuitar; behaviour read from its source, written here independently): 1 when activating the
// calling reference would be a crime (the game's own check, 0x579690) and it is not a teammate of the player, or when
// it is an actor fighting the player or one the player's compass shows as hostile.
#define FNV_REF_CRIME_TO_ACTIVATE 0x00579690u   // TESObjectREFR (thiscall, bool)
#define FNV_ACTOR_IS_TEAMMATE 0x00566950u       // Actor (thiscall, bool)
#define FNV_ACTOR_IN_COMBAT_WITH 0x008bc700u    // Actor::IsInCombatWithActor(actor) (thiscall, bool)
static int actor_ref(uint32_t ref) {
    return refr_ok(ref) && (rds8(ref + 4) == 59 || rds8(ref + 4) == 60);
}
static int compass_hostile(uint32_t ref) {   // the player's list of perceived actors (+0xd48): {actor, hostile}
    uint32_t pl = rds32(FNV_PLAYER_PTR);
    for (uint32_t n = pl ? rds32(pl + 0xd48) : 0; n; n = rds32(n + 4)) {
        uint32_t e = rds32(n);
        if (e && rds32(e) == ref && rds8(e + 4)) return 1;
    }
    return 0;
}
static int c_iscrimeorenemy(const FMECall *c, double *r) {
    uint32_t ref = c->this_obj, pl = rds32(FNV_PLAYER_PTR);
    *r = 0;
    if (!refr_ok(ref)) return 1;
    int actor = actor_ref(ref);
    int crime = (fx->call_this(FNV_REF_CRIME_TO_ACTIVATE, ref, 0, NULL) & 0xff) != 0;
    if (crime && (!actor || !(fx->call_this(FNV_ACTOR_IS_TEAMMATE, ref, 0, NULL) & 0xff)))
        *r = 1;
    else if (actor && ((pl && (fx->call_this(FNV_ACTOR_IN_COMBAT_WITH, ref, 1, &pl) & 0xff)) || compass_hostile(ref)))
        *r = 1;
    return 1;
}
// ---- JIP's sound commands. The game's playing sounds (BSAudioManager 0x11f6ef0: a map of key -> BSGameSound at +0x54,
// buckets +0x5c, count of buckets +0x58; entries are {next, key, value}) do not say which Sound form they came from.
// JIP adds that with a patch of its own; here the function that fills a sound handle from a Sound form (0x82d400,
// hooked at 0x82d416 in hooks.txt) notes key -> form in a table of FME's own.
static struct {
    uint32_t key, sound;
} snd_src[4096];
void fme_sound_props(uint32_t key, uint32_t sound) {
    if ((int32_t)key >= 0 && sound) {
        snd_src[key & 4095].key = key;
        snd_src[key & 4095].sound = sound;
    }
}
static uint32_t snd_source(uint32_t key) {
    return snd_src[key & 4095].key == key ? snd_src[key & 4095].sound : 0;
}
static uint32_t nimap_find(uint32_t map, uint32_t key) {
    uint32_t nb = rds32(map + 4), bk = rds32(map + 8);
    if (!nb || !bk) return 0;
    int guard = 0;
    for (uint32_t e = rds32(bk + 4 * (key % nb)); e && guard < 4096; e = rds32(e), guard++)
        if (rds32(e + 4) == key) return rds32(e + 8);
    return 0;
}
// calls fn for every playing sound made from that Sound form; stops when fn returns nonzero
static int snd_each(uint32_t sound, int (*fn)(uint32_t key, uint32_t gs, void *u), void *u) {
    uint32_t am = 0x011f6ef0u, nb = rds32(am + 0x58), bk = rds32(am + 0x5c);
    if (!nb || !bk || nb > 65536) return 0;
    for (uint32_t i = 0; i < nb; i++) {
        int guard = 0;
        for (uint32_t e = rds32(bk + 4 * i); e && guard < 4096; e = rds32(e), guard++) {
            uint32_t key = rds32(e + 4), gs = rds32(e + 8);
            if (gs && snd_source(key) == sound && fn(key, gs, u)) return 1;
        }
    }
    return 0;
}
// IsSoundPlaying sound [ref] (JIP; from its source): whether a sound made from that form is playing; with a reference,
// only one playing on an object of that reference (the manager's map key -> NiAVObject at +0x84; the object's
// reference is the +0xcc of the nearest BSFadeNode above it), and never when the reference has no 3D.
static int snd_on_ref(uint32_t key, uint32_t gs, void *u) {
    (void)gs;
    uint32_t ref = *(uint32_t *)u;
    if (!ref) return 1;
    int guard = 0;
    for (uint32_t o = nimap_find(0x011f6ef0u + 0x84, key); o && guard < 64; o = rds32(o + 0x18), guard++)
        if (rds32(o) == 0x010a8f90u && rds32(o + 0xcc)) return rds32(o + 0xcc) == ref;
    return 0;
}
static int c_issoundplaying(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ref = HAS(1) ? a[1].u : 0;
    if (!a[0].u) return 1;
    if (ref) {
        uint32_t rs = rds32(ref + 0x64);
        if (!rs || !rds32(rs + 0x14)) return 1;
    }
    *r = snd_each(a[0].u, snd_on_ref, &ref);
    return 1;
}
// SetSoundTraitNumeric sound trait value (JIP). The traits, their units and limits are those of JIP LN NVSE
// (jazzisparis, GPL-3.0, https://github.com/jazzisparis/JIP-LN-NVSE). Written as a table of the Sound record's fields: where each trait
// is stored, how wide, in what unit, and the range the field holds. The value is cut to a whole number, converted to
// the field's unit and held to its range. Static attenuation ignores the sign and is also given to the sound's
// playing instances (BSGameSound +0x18). The two time traits scale 0..1434 onto a byte without cutting first.
// Not done here: trait 2 changing the pitch of instances already playing, which is a feature of JIP's own patch.
// GetSoundTraitNumeric is this table read the other way, static attenuation as a negative number; both compared
// with the game on Windows.
typedef struct {
    uint8_t off, bytes;
    int16_t mul, div;
    int32_t lo, hi;
    uint8_t kind;
} SndTrait;   // kind: 1 magnitude, 2 time, 3 signed
static const SndTrait snd_traits[13] = {
    {0x44, 1, 1, 5, 0, 255, 0},       // 0 minimum attenuation distance, in fives
    {0x45, 1, 1, 100, 0, 255, 0},     // 1 maximum attenuation distance, in hundreds
    {0x46, 1, 1, 1, -100, 100, 3},    // 2 frequency adjustment, percent
    {0x4c, 2, 100, 1, 0, 10000, 1},   // 3 static attenuation, hundredths of a dB
    {0x4e, 1, 1, 1, 0, 255, 2},       // 4 end time
    {0x4f, 1, 1, 1, 0, 255, 2},       // 5 start time
    {0x50, 2, 1, 1, 0, 100, 0},     {0x52, 2, 1, 1, 0, 100, 0}, {0x54, 2, 1, 1, 0, 100, 0},
    {0x56, 2, 1, 1, 0, 100, 0},     {0x58, 2, 1, 1, 0, 100, 0},   // 6-10 attenuation curve
    {0x5a, 2, 1, 1, 0, 100, 0},                                   // 11 reverb attenuation
    {0x5c, 4, 1, 1, 0, 255, 0},                                   // 12 priority
};
#define SND_TIME_FULL 1434.0f   // the value the time traits map onto 255
static int snd_set_att(uint32_t key, uint32_t gs, void *u) {
    (void)key;
    wrs16(gs + 0x18, (uint16_t)*(int *)u);
    return 0;
}
static int c_setsoundtraitnumeric(const FMECall *c, double *r) {
    (void)r;
    ARGS(3);
    uint32_t snd = a[0].u, trait = a[1].u;
    if (!snd || trait >= 13) return 1;
    const SndTrait *t = &snd_traits[trait];
    float val = a[2].type == FME_PARAM_FLOAT ? a[2].f : (float)(int32_t)a[2].u;
    long long whole = (long long)val, stored;
    if (t->kind == 2)
        stored = whole < 0 ? 0 : (long long)(val * (255.0f / SND_TIME_FULL));
    else {
        if (t->kind == 1 && whole < 0) whole = -whole;
        stored = whole < 0 && t->lo >= 0 ? 0 : whole * t->mul / t->div;
    }
    if (stored < t->lo) stored = t->lo;
    if (stored > t->hi) stored = t->hi;
    if (t->bytes == 1)
        wrs8(snd + t->off, (uint8_t)stored);
    else if (t->bytes == 2)
        wrs16(snd + t->off, (uint16_t)stored);
    else
        wrs32(snd + t->off, (uint32_t)stored);
    if (trait == 3) {
        int v = (int)stored;
        snd_each(snd, snd_set_att, &v);
    }
    return 1;
}
static int c_getsoundtraitnumeric(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t snd = a[0].u, trait = a[1].u;
    if (!snd || trait >= 13) return 1;
    const SndTrait *t = &snd_traits[trait];
    double raw = t->bytes == 1   ? (t->kind == 3 ? (double)(int8_t)rds8(snd + t->off) : (double)rds8(snd + t->off))
                 : t->bytes == 2 ? (double)rds16(snd + t->off)
                                 : (double)rds32(snd + t->off);
    *r = t->kind == 2   ? raw * (SND_TIME_FULL / 255.0f)
         : t->kind == 1 ? -(raw * t->div / t->mul)
                        : raw * t->div / t->mul;
    return 1;   // static attenuation reads back negative, as on Windows
}
// SetSoundSourceFile sound path (JIP; from its source): the form's file, through the game's TESSoundFile::Set (0x489100)
static int c_setsoundsourcefile(const FMECall *c, double *r) {
    (void)r;
    ARGS(2);
    if (!a[0].u || !a[1].s) return 1;
    uint32_t n = gstrdup(a[1].s);
    fx->call_this(0x00489100u, a[0].u + 0x30, 1, &n);
    gfree(n);
    return 1;
}
// TogglePipBoyLight [on] (JIP; from its source): returns whether the light is on (the player's magic target, +0x94, has
// the Pip-Boy light spell's effect: 0x822b90); an argument that differs switches it: on = the player's magic caster
// (+0x88) casts the spell, off = the effect is removed (0x824400); then the Pip-Boy manager (InterfaceManager +0x174)
// is told for the first- and third-person models (0x7fa310).
static int c_togglepipboylight(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t pl = rds32(FNV_PLAYER_PTR), spell = rds32(0x011c358cu), im = rds32(FNV_INTERFACE);
    if (!pl || !spell) return 1;
    uint32_t ha[2] = {spell + 0x18, 1}, state = fx->call_this(0x00822b90u, pl + 0x94, 2, ha) & 0xff ? 1 : 0;
    *r = state;
    if (!HAS(0) || (a[0].u != 0) == state) return 1;
    uint32_t on = a[0].u != 0;
    if (on) {
        uint32_t ca[2] = {spell, 0};
        fx->call_this(rds32(rds32(pl + 0x88)), pl + 0x88, 2, ca);
    } else {
        uint32_t ra[3] = {spell + 0x18, 0, 0};
        fx->call_this(0x00824400u, pl + 0x94, 3, ra);
    }
    uint32_t pm = im ? rds32(im + 0x174) : 0;
    if (pm) {
        uint32_t m1[3] = {1, on, 1}, m3[3] = {0, on, 1};
        fx->call_this(0x007fa310u, pm, 3, m1);
        fx->call_this(0x007fa310u, pm, 3, m3);
    }
    return 1;
}
// ToggleVanityWheel [on] (JIP; from its source): returns whether the mouse wheel moves the third-person camera in and
// out; an argument switches it. JIP changes one byte of the game's code at 0x945a29 so the wheel block is always
// skipped; here a hook at that jump (0x945a28, hooks.txt) skips it while fme_vanity_off is set.
int fme_vanity_off;
static int c_togglevanitywheel(const FMECall *c, double *r) {
    ARGS(1);
    *r = !fme_vanity_off;
    if (HAS(0)) fme_vanity_off = !a[0].u;
    return 1;
}
// TogglePipBoy [menu] (JohnnyGuitar; documented, details from its source): with no menu, or 1002 inventory / 1003 stats /
// 1023 data: opens the Pip-Boy on it when it is closed (mode 0), closes it when it is fully open (mode 3); returns 1.
static int c_togglepipboy(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t menu = HAS(0) ? a[0].u : 0, im = rds32(FNV_INTERFACE);
    if (!im || !(menu == 0 || menu == 1002 || menu == 1003 || menu == 1023)) return 1;
    uint32_t mode = rds32(im + 0x4bc), open_args[2] = {0, menu}, zero = 0;
    if (mode == 0)
        fx->call_this(0x0070f4e0u, im, 2, open_args);
    else if (mode == 3)
        fx->call_this(0x0070f690u, im, 1, &zero);
    *r = 1;
    return 1;
}
// GetCustomMapMarker (JohnnyGuitar): the player's map marker reference, from the game's own function (0x77a400)
static int c_custommapmarker(const FMECall *c, double *r) {
    (void)c;
    uint32_t pl = rds32(FNV_PLAYER_PTR), m = pl ? fx->call_this(0x0077a400u, pl, 0, NULL) : 0;
    ret_fid(r, m);
    return 1;
}
// SendStealingAlarm container [check items] (JohnnyGuitar; from its source): the calling actor is reported as stealing
// from the container (Actor::StealAlarm with the container's owner). With check items, only when the container has an
// owner and the actor carries something owned by that owner. Returns 1 when the alarm was sent.
int fme_inventory_has_owner(uint32_t ref, uint32_t owner);
static int c_sendstealingalarm(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t who = c->this_obj, cont = a[0].u;
    if (!actor_ref(who) || !refr_ok(cont)) return 1;
    uint32_t owner = fx->call_this(0x00567790u, cont, 0, NULL);
    if (HAS(1) && a[1].u && !(owner && fme_inventory_has_owner(who, owner))) return 1;
    uint32_t sa[5] = {cont, 0, 0, 1, owner};
    fx->call_this(0x008bfa40u, who, 5, sa);
    *r = 1;
    return 1;
}
// IsIdlePlayingEx idle (JIP, documented): whether that Idle Animation is being played on the calling actor. The actor's
// animation data (virtual 121) holds the idle being played at +0x124 and the one queued at +0x128 (the game's own
// IsIdlePlaying reads +0x124); each names its TESIdleForm at +0x2c.
static int c_isidleplayingex(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ref = c->this_obj;
    if (!refr_ok(ref) || !a[0].u) return 1;
    uint32_t ad = fx->call_this(rds32(rds32(ref) + 0x1e4), ref, 0, NULL);
    if (!ad) return 1;
    for (int k = 0; k < 2; k++) {
        uint32_t idle = rds32(ad + 0x124 + 4u * (uint32_t)k);
        if (idle && getenv("FME_TRACE_IDLE")) {
            char hx[400];
            int o = 0;
            for (uint32_t i = 0; i < 0x50; i += 4)
                o += snprintf(hx + o, sizeof hx - (size_t)o, "%08X ", rds32(idle + i));
            fx->log("idle %d of %08X (asked for %08X): %s", k, ref, a[0].u, hx);
        }
        if (idle && rds32(idle + 0x2c) == a[0].u) *r = 1;
    }
    return 1;
}
// WorldToScreen xOut yOut zOut x y z handleType [reference] (JohnnyGuitar; documented, details from its source, written
// here independently). A world point (or an offset from the reference's position) through the world camera's
// world-to-camera matrix into its viewport: X and Y from 0 to 1 (Y from the top), Z the depth divided by w. Returns 1
// when the point is in front of the camera and inside the viewport. Otherwise 0, and for handleType 0 and 1 the point is
// brought back to where its direction leaves the screen: onto a circle around the centre (1), or onto the square (0);
// handleType 2 leaves the raw values.
// The scene's NiCamera: world-to-camera 4x4 at +0x9c, viewport (left, right, top, bottom) at +0x100. JohnnyGuitar keeps a
// copy of these taken when the world camera is updated; here they are read when the command runs.
#define FNV_SCENEGRAPH 0x011deb7cu   // the world SceneGraph*; its NiCamera at +0xac
static int c_worldtoscreen(const FMECall *c, double *r) {
    FMEArg a[8];
    memset(a, 0, sizeof a);
    *r = 0;
    int ok_ = fx->extract_args(c, a, 8);
    uint32_t sg = rds32(FNV_SCENEGRAPH), cam = sg ? rds32(sg + 0xac) : 0;
    if (getenv("FME_TRACE_W2S")) {
        static int n;
        if (n++ < 6)
            fx->log(
                "WorldToScreen: args ok %d, scene graph %08X camera %08X, out vars %08X %08X %08X in %g %g %g mode %u ref %08X",
                ok_, sg, cam, a[0].u, a[1].u, a[2].u, a[3].f, a[4].f, a[5].f, a[6].u, a[7].u);
    }
    if (!ok_ || !cam) return 1;
    double p[3] = {a[3].f, a[4].f, a[5].f};
    uint32_t ref = HAS(7) ? a[7].u : 0;
    int mode = (int)a[6].u;
    if (refr_ok(ref)) {
        p[0] += rdsf(ref + 0x30);
        p[1] += rdsf(ref + 0x34);
        p[2] += rdsf(ref + 0x38);
    }
    double row[4];
    for (int i = 0; i < 4; i++)
        row[i] = p[0] * rdsf(cam + 0x9c + 16u * (uint32_t)i) + p[1] * rdsf(cam + 0x9c + 16u * (uint32_t)i + 4) +
                 p[2] * rdsf(cam + 0x9c + 16u * (uint32_t)i + 8) + rdsf(cam + 0x9c + 16u * (uint32_t)i + 12);
    double left = rdsf(cam + 0x100), right = rdsf(cam + 0x104), top = rdsf(cam + 0x108), bottom = rdsf(cam + 0x10c);
    double x = row[0], y = row[1], z = 0, w = row[3];
    int on = 0;
    if (w != 0) {
        int behind = !(w > 0.00001);
        double k = (behind ? -1.0 : 1.0) / w;
        z = row[2] / w;
        x = x * k * (right - left) / 2 + (right + left) / 2;
        y = top - (y * k * (top - bottom) / 2 + (top + bottom) / 2);
        on = !behind && x >= left && x <= right && y >= bottom && y <= top;
        if (!on && mode < 2) {
            double cx = right / 2, cy = top / 2, d = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy)),
                   t = d != 0 ? cy / d : 0;
            x = cx + (x - cx) * t;
            y = cy + (y - cy) * t;   // on the circle of radius cy around the centre
            if (mode == 0) {         // out to the square around that circle
                double u = x - 0.5, v = y - 0.5, div = v * v > 0.125 ? fabs(v) : fabs(u);
                if (div != 0) {
                    x = 0.5 * (u / div + 1);
                    y = 0.5 * (v / div + 1);
                }
            }
            x = x < 0 ? 0 : x > 1 ? 1 : x;
            y = y < 0 ? 0 : y > 1 ? 1 : y;
        }
    }
    if (a[0].u >= 0x10000) wrsd(a[0].u + 8, (float)x);
    if (a[1].u >= 0x10000) wrsd(a[1].u + 8, (float)y);
    if (a[2].u >= 0x10000) wrsd(a[2].u + 8, (float)z);
    *r = on;
    return 1;
}
// GetCrosshairWater (JIP; documented, details from its source): the water form of the placeable water under the
// crosshair (InterfaceManager's crosshair reference at +0xfc; a BGSPlaceableWater base, form type 0x23, names its
// TESWaterForm at +0x4c), else nothing.
static int c_crosshairwater(const FMECall *c, double *r) {
    (void)c;
    uint32_t im = rds32(FNV_INTERFACE), ref = im ? rds32(im + 0xfc) : 0, base = refr_ok(ref) ? rds32(ref + 0x20) : 0;
    ret_fid(r, base && rds8(base + 4) == 0x23 ? rds32(base + 0x4c) : 0);
    return 1;
}
// GetProjectileRefSource (JIP; from its source): the reference that fired the calling projectile (Projectile +0xfc).
// A projectile is a reference of form type 0x3d..0x40 (missile, grenade, beam, flame) or 0x69 (continuous beam).
static int c_projectilesource(const FMECall *c, double *r) {
    uint32_t p = c->this_obj;
    *r = 0;
    if (!p) return 1;
    uint32_t t = rds8(p + 4);
    if (!((t >= 0x3d && t <= 0x40) || t == 0x69)) return 1;
    ret_fid(r, rds32(p + 0xfc));
    return 1;
}
uint32_t fme_equipped_item_ref(uint32_t actor, int slot);
static int c_equippeditemref(const FMECall *c, double *r) {
    ARGS(1);
    uint64_t id = fme_equipped_item_ref(c->this_obj, (int)a[0].u);
    memcpy(r, &id, 8);
    return 1;
}
static int c_bodypartname(const FMECall *c,
                          double *r) {   // BGSBodyPartData: 15 parts from +0x34; a part's name (BSString) at +0x1c
    ARGS(2);
    uint32_t f = a[0].u, part = f && rds8(f + 4) == 0x57 && a[1].u < 15 ? rds32(f + 0x34 + 4 * a[1].u) : 0;
    uint32_t nm = part ? rds32(part + 0x1c) : 0;
    *r = fme_str_new(nm ? (const char *)gp(nm) : "", mod2(c));
    return 1;
}
static int c_fatan2(const FMECall *c, double *r) {
    ARGS(2);
    *r = atan2((double)a[0].f, (double)a[1].f) * 180.0 / 3.14159265358979323846;
    return 1;
}

// ---- actors, perks and effects ----
// Game functions (fnv_decomp): a float result comes back on the x87 stack and is popped here.
#define FNV_HANDLE_ENTRYPOINT                                                                                          \
    0x005e58f0u   // BGSEntryPoint::HandleEntryPoint(entry point, actor, filter forms..., float *value) (cdecl)
#define FNV_ENTRYPOINT_TABLE                                                                                           \
    0x01196ee0u   // 16 bytes an entry point: +4 how many filters (the actor included), +0xc the function type
#define FNV_HAS_SPELL 0x00822b90u         // MagicTarget::IsSpellTarget(item, inactive too) (thiscall)
#define FNV_GET_IRONSIGHTS 0x008bbc10u    // Actor::GetIronSights (thiscall)
#define FNV_SCOPE_VISIBLE 0x00709cb0u     // Interface::IsGunScopeVisible (cdecl)
#define FNV_IS_IN_AIR 0x009337b0u         // MobileObject::IsInAir (thiscall)
#define FNV_INV_WEIGHT 0x008a0cd0u        // Actor::GetInventoryWeight(actor + 0xa4) (cdecl): float
#define FNV_CALC_RUN 0x00884d20u          // Actor::CalculateCachedRunSpeed (thiscall on actor + 0xa8): float
#define FNV_CALC_WALK 0x00884c80u         // Actor::CalculateCachedWalkSpeed (the same)
#define FNV_WEAP_AMMO 0x00525980u         // TESObjectWEAP::GetCurrentAmmo(holder) (thiscall)
#define VT_ENTRYPOINT_ENTRY 0x01046d0cu   // BGSEntryPointPerkEntry: +8 entry point, +9 function, +0xc its data
#define VT_ONE_VALUE 0x010462c0u          // BGSEntryPointFunctionDataOneValue: +4 the value
uint32_t fme_equipped_object(uint32_t ref, int slot);   // fme_nvse_refs.c
static double fpop(const FMECall *c) {
#ifdef MACBETH_HOST
    return fme_x87_pop(c->cpu ? c->cpu : rt_cpu());
#else
    CPU *cpu = c->cpu ? c->cpu : rt_cpu();
    double v = cpu->st[cpu->top & 7];
    cpu->top = (cpu->top + 1) & 7;
    return v;
#endif
}
static int is_actor(uint32_t f) {
    return f >= 0x10000 && (rds8(f + 4) == 59 || rds8(f + 4) == 60);
}
static uint32_t player(void) {
    return rds32(FNV_PLAYER_PTR);
}
static void ret_id(double *r, uint32_t form) {
    uint64_t id = form ? FORM_ID(form) : 0;
    memcpy(r, &id, 8);
}

static int c_perkmodifier(const FMECall *c,
                          double *r) {   // entry point, base value, filter forms: the value after the actor's perks
    ARGS(4);
    *r = a[1].f;
    uint32_t ep = a[0].u, actor = c->this_obj;
    if (!is_actor(actor) || ep >= 74 || rds32(FNV_ENTRYPOINT_TABLE + 16 * ep + 0xc) != 0) return 1;
    int nf = (int)rds8(FNV_ENTRYPOINT_TABLE + 16 * ep + 4) - 1;
    if (nf < 0 || nf > 2) return 1;
    uint32_t val = gcalloc(1, 4), ga[5] = {ep, actor};
    int n = 2;
    wrsf(val, a[1].f);
    for (int i = 0; i < nf; i++)
        ga[n++] = HAS(2 + i) ? a[2 + i].u : 0;
    ga[n++] = val;
    fx->call(FNV_HANDLE_ENTRYPOINT, n, ga);
    *r = rdsf(val);
    gfree(val);
    return 1;
}
static uint32_t perk_entry(uint32_t perk, int idx) {   // the entries: a list at perk +0x48
    if (!perk || rds8(perk + 4) != 86) return 0;
    for (uint32_t node = perk + 0x48; node; node = rds32(node + 4))
        if (idx-- == 0) return rds32(node);
    return 0;
}
static int c_setperkvalue1(const FMECall *c, double *r) {   // perk, entry index, value
    ARGS(3);
    uint32_t e = a[0].u ? perk_entry(a[0].u, (int)a[1].u) : 0,
             d = e && rds32(e) == VT_ENTRYPOINT_ENTRY ? rds32(e + 0xc) : 0;
    if (d && (rds32(d) == VT_ONE_VALUE || rds32(d) == 0x01046300u)) {
        wrsf(d + 4, a[2].f);
        *r = 1;
    }
    return 1;
}
uint32_t fme_component(uint32_t form, const char *cls);   // fme_nvse_forms.c
static uint32_t effect_item(
    uint32_t item,
    int idx) {   // a magic item's effects (actor effects, object effects, ingestibles): a list at its MagicItem part +0x10
    uint32_t mi = item ? fme_component(item, "MagicItem") : 0;
    for (uint32_t node = mi ? mi + 0x10 : 0; node; node = rds32(node + 4))
        if (idx-- == 0) return rds32(node);
    return 0;
}
static int c_seteffecttrait(const FMECall *c,
                            double *r) {   // item, effect index, trait (0 magnitude, 1 area, 2 duration), value
    ARGS(4);
    uint32_t e = effect_item(a[0].u, (int)a[1].u);
    if (!e || a[2].u > 2) return 1;
    wrs32(e + 4 * a[2].u, a[3].u);
    *r = 1;
    return 1;
}
static double armor_class(uint32_t actor, uint32_t armor) {
    if (!armor && is_actor(actor)) armor = fme_equipped_object(actor, 2);
    if (!armor || FORM_TYPE(armor) != 24) return 0;
    uint8_t flags = rds8(armor + 0x78);
    return flags & 0x80 ? 3 : flags & 8 ? 2 : 1;
}
static double spell_target(uint32_t actor, uint32_t item) {
    if (!is_actor(actor) || !item) return 0;
    uint32_t mt = fx->call_this(rds32(rds32(actor) + 4 * 103), actor, 0, NULL);
    uint32_t args[] = {item, 1};
    return mt && (fx->call_this(FNV_HAS_SPELL, mt, 2, args) & 0xff);
}
int fme_actor_faction_rank(uint32_t actor, uint32_t faction);
static double in_faction_list(uint32_t actor, uint32_t list) {
    if (!is_actor(actor) || !list || FORM_TYPE(list) != 85) return 0;
    for (uint32_t node = list + 0x18; node; node = rds32(node + 4)) {
        uint32_t faction = rds32(node);
        if (faction && FORM_TYPE(faction) == 8 && fme_actor_faction_rank(actor, faction) >= 0) return 1;
    }
    return 0;
}
static double radiation_level(uint32_t actor, uint32_t unused) {
    (void)unused;
    uint32_t proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    if (!proc || rds32(proc + 0x28)) return 0;
    // HighProcess radiation rates. For NPCs these cached values approximate the
    // emitter and water scan JIP performs separately.
    double rate = rdsf(proc + 0x238) + rdsf(proc + 0x23c);
    uint32_t fn = rds32(rds32(proc) + 0x76c);
    if (fn) {
        fx->call_this(fn, proc, 0, NULL);
        rate += fpop(&(FMECall){.cpu = rt_cpu()});
    }
    return rate;
}
static int c_armorclass(const FMECall *c, double *r) {
    ARGS(1);
    *r = armor_class(c->this_obj, a[0].u);
    return 1;
}
static int c_isspelltarget(const FMECall *c, double *r) {
    ARGS(1);
    *r = spell_target(c->this_obj, a[0].u);
    return 1;
}
static int c_in_faction_list(const FMECall *c, double *r) {
    ARGS(1);
    *r = in_faction_list(c->this_obj, a[0].u);
    return 1;
}
static int c_radiation(const FMECall *c, double *r) {
    *r = radiation_level(c->this_obj, 0);
    return 1;
}
// CTDA calls Eval(thisObj, arg1, arg2, result) with resolved arguments.
// It does not pass a script bytecode stream to Execute.
typedef double (*ConditionFn)(uint32_t, uint32_t);
static void condition_tramp(CPU *c, uintptr_t ctx) {
    uint32_t out = ARG(3);
    if (out) wrsd(out, ((ConditionFn)ctx)(ARG(0), ARG(1)));
    c->eax = 1;
}
static double immersion(const FMECall *);
static double eval_water(uint32_t actor, uint32_t unused) {
    return immersion(&(FMECall){.this_obj = actor}) > 0;
}
static double eval_ranged(uint32_t actor, uint32_t unused) {
    uint32_t weapon = is_actor(actor) ? fme_equipped_object(actor, 5) : 0;
    return weapon && FORM_TYPE(weapon) == 40 && (fx->call_this(0x4c0c30, weapon, 0, NULL) & 255);
}
static double eval_perk(uint32_t actor, uint32_t perk) {
    if (!is_actor(actor) || !perk || FORM_TYPE(perk) != 86) return -1;
    return fx->call_this(rds32(rds32(actor) + 0x4a0), actor, 2, (uint32_t[]){perk, 0}) & 255;
}
static int c_ranged(const FMECall *c, double *r) {
    *r = eval_ranged(c->this_obj, 0);
    return 1;
}
uint32_t fme_jip_condition(FMEExecute fn, const char *name) {
    ConditionFn eval = fn == c_armorclass ? armor_class : fn == c_isspelltarget ? spell_target :
                       fn == c_in_faction_list ? in_faction_list : fn == c_radiation ? radiation_level : NULL;
    if (!strcmp(name, "IsInWater")) eval = eval_water;
    if (!strcmp(name, "IsEquippedWeaponRanged")) eval = eval_ranged;
    if (!strcmp(name, "GetPerkRank")) eval = eval_perk;
    return eval ? rt_host_fn_ctx(condition_tramp, (uintptr_t)eval, name) : 0;
}
static int c_ironsights(const FMECall *c, double *r) {
    (void)c;
    uint32_t p = player();
    *r = p ? (fx->call_this(FNV_GET_IRONSIGHTS, p, 0, NULL) & 0xff) != 0 : 0;
    return 1;
}
static int c_usingscope(const FMECall *c, double *r) {
    (void)c;
    *r = (fx->call(FNV_SCOPE_VISIBLE, 0, NULL) & 0xff) != 0;
    return 1;
}
static int c_isinair(const FMECall *c, double *r) {
    *r = is_actor(c->this_obj) ? (fx->call_this(FNV_IS_IN_AIR, c->this_obj, 0, NULL) & 0xff) != 0 : 0;
    return 1;
}
static int c_invweight(const FMECall *c, double *r) {
    ARGS(1);
    if (!is_actor(c->this_obj)) return 1;
    uint32_t sub = c->this_obj + 0xa4;
    fx->call(FNV_INV_WEIGHT, 1, &sub);
    *r = fpop(c);
    return 1;   // it takes the actor's subobject at +0xa4
}
// GetCalculatedWeaponDamage / GetCalculatedWeaponDPS [weapon]: the game's own figures, as the Pip-Boy shows them
// (CombatFormulas: damage for display 0x6450f0, damage per second 0x645380), for the player.
#define FNV_DISPLAY_DAMAGE 0x006450f0u   // (weapon, condition, inventory item, ammo) cdecl, float
#define FNV_WEAPON_DPS                                                                                                 \
    0x00645380u   // (owner, weapon, condition, perks, item, reload, no jams, skill, crit chance, crit mult, sneak, special, ammo) cdecl, float
static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static uint32_t weapon_arg(const FMECall *c, uint32_t given) {
    uint32_t w = given ? given : c->this_obj;
    if (refr_ok(w)) w = rds32(w + 0x20);
    return w && rds8(w + 4) == 0x28 ? w : 0;
}
static int c_calcdamage(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t w = weapon_arg(c, a[0].u);
    if (!w) return 1;
    uint32_t args[4] = {w, fbits(1.0f), 0, 0};
    fx->call(FNV_DISPLAY_DAMAGE, 4, args);
    *r = fpop(c);
    return 1;
}
static int c_calcdps(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t w = weapon_arg(c, a[0].u), pl = rds32(FNV_PLAYER_PTR);
    if (!w || !pl) return 1;
    uint32_t args[13] = {
        pl + 0xa4,   w, fbits(1.0f), 1, 0, 0, 0,
        0xffffffffu, 0, 0,           0, 0, 0};   // perks counted; no reload time, jams as they come (the Windows figures)
    fx->call(FNV_WEAPON_DPS, 13, args);
    *r = fpop(c);
    return 1;
}
// GetWaterImmersionPerc / IsInWater: how much of the actor's height is under water, 0 to 1, by the game's own measure
// (Actor's water depth at a height, 0x885560, asked at the actor's feet). GetActorVelocity [axis]: the actor's linear
// velocity (MobileObject::GetLinearVelocity, 0x931f30); with no axis, the vector's length.
#define FNV_ACTOR_WATER_DEPTH 0x00885560u   // Actor::(z, cell) thiscall, float
#define FNV_MOBILE_VELOCITY 0x00931f30u     // MobileObject::(NiPoint3 *out) thiscall
static double immersion(const FMECall *c) {
    uint32_t actor = c->this_obj;
    if (!is_actor(actor) || !rds32(actor + 0x68) || !rds32(actor + 0x40)) return 0;
    uint32_t args[2] = {rds32(actor + 0x38), 0};
    fx->call_this(FNV_ACTOR_WATER_DEPTH, actor, 2, args);
    return fpop(c);
}
static int c_immersion(const FMECall *c, double *r) {
    *r = immersion(c);
    return 1;
}
static int c_isinwater(const FMECall *c, double *r) {
    *r = immersion(c) > 0;
    return 1;
}
static int c_actorvelocity(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t actor = c->this_obj;
    if (!is_actor(actor) || !rds32(actor + 0x68)) return 1;
    uint32_t buf = gstrdup("0123456789abcdef");
    fx->call_this(FNV_MOBILE_VELOCITY, actor, 1, &buf);
    float v[3] = {rdsf(buf), rdsf(buf + 4), rdsf(buf + 8)};
    gfree(buf);
    int ax = HAS(0) && a[0].s ? toupper((unsigned char)a[0].s[0]) - 'X' : -1;
    *r = ax >= 0 && ax <= 2 ? v[ax] : sqrt((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
    return 1;
}
// SortFormsByType forms types (two arrays, or their IDs): the forms whose type is in the types array first, type by type in
// that array's order, each group in the reverse of its order in the forms array; then the rest as they were (run 15 on Windows).
static int c_sortformsbytype(const FMECall *c, double *r) {
    ARGS(2);
    Arr *fa = fme_arr(a[0].u), *ta = fme_arr(a[1].u);
    if (!fa) return 1;
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint8_t *used = calloc(fa->n ? fa->n : 1, 1), *type = malloc(fa->n ? fa->n : 1);
    for (uint32_t i = 0; i < fa->n; i++) {
        uint32_t f = fa->el[i].v.type == V_FORM && fa->el[i].v.form ? fx->lookup_form(fa->el[i].v.form) : 0;
        if (refr_ok(f)) f = rds32(f + 0x20);
        type[i] = f ? rds8(f + 4) : 0;
    }
    for (uint32_t t = 0; ta && t < ta->n; t++) {
        if (ta->el[t].v.type != V_NUM) continue;
        int want = (int)ta->el[t].v.n;
        for (uint32_t i = fa->n; i-- > 0;)
            if (!used[i] && fa->el[i].v.type == V_FORM && type[i] == want) {
                used[i] = 1;
                Val v = fa->el[i].v;
                fme_arr_push(id, &v);
            }
    }
    for (uint32_t i = 0; i < fa->n; i++)
        if (!used[i] && fa->el[i].v.type == V_FORM) {
            Val v = fa->el[i].v;
            fme_arr_push(id, &v);
        }
    free(used);
    free(type);
    return 1;
}
// GetTerrainHeight x y: the land's height at a point of the loaded exterior (TES::GetCellForPoint 0x4519d0, then
// TESObjectCELL::GetLandHeight 0x5547c0). Where nothing is loaded Windows gives -2048 (run 15), not the documented 0.
#define FNV_TES_PTR 0x011dea10u
static int c_terrainheight(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t tes = rds32(FNV_TES_PTR);
    *r = -2048;
    if (!tes) return 1;
    float x = (float)a[0].f, y = (float)a[1].f;
    uint32_t pa[3] = {fbits(x), fbits(y), 0};
    uint32_t cell = fx->call_this(0x004519d0u, tes, 3, pa);
    if (!cell || rds8(cell + 4) != 0x39) return 1;
    uint32_t buf = gstrdup("0123456789abcdef");
    wrsf(buf, x);
    wrsf(buf + 4, y);
    wrsf(buf + 8, 0);
    wrsf(buf + 12, 0);
    uint32_t ha[2] = {buf, buf + 12};
    if (fx->call_this(0x005547c0u, cell, 2, ha) & 0xff) *r = rdsf(buf + 12);
    gfree(buf);
    return 1;
}
#define FNV_ACTOR_SETAV 0x00880700u   // Actor::SetActorValue(which, value) (thiscall)
static int c_setspeedmult(
    const FMECall *c,
    double *r) {   // the actor's SpeedMult value (21) set, then its speeds worked out again; no value: only that
    ARGS(1);
    uint32_t actor = c->this_obj;
    if (!is_actor(actor) || !rds32(actor + 0x68)) return 1;
    if (HAS(0)) {
        float v = (float)(int32_t)a[0].u;
        uint32_t sa[2] = {21, 0};
        memcpy(&sa[1], &v, 4);
        fx->call_this(FNV_ACTOR_SETAV, actor, 2, sa);
    }
    fx->call_this(FNV_CALC_RUN, actor + 0xa8, 0, NULL);
    fpop(c);
    fx->call_this(FNV_CALC_WALK, actor + 0xa8, 0, NULL);
    fpop(c);
    *r = 1;
    return 1;
}
static int c_currentammo(const FMECall *c, double *r) {
    (void)c;
    uint32_t p = player(), w = p ? fme_equipped_object(p, 5) : 0;
    ret_id(r, w ? fx->call_this(FNV_WEAP_AMMO, w, 1, &p) : 0);
    return 1;
}

// CallAfterSeconds seconds script: the script called as a user function once the time has passed
typedef struct {
    double at;
    uint32_t script;
} Later;
static Later later[64];
static int nlater;
static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static int c_callafter(const FMECall *c, double *r) {
    ARGS(3);
    if (a[1].u && nlater < 64) {
        later[nlater++] = (Later){now_s() + a[0].f, FORM_ID(a[1].u)};
        *r = 1;
    }
    return 1;
}
static void later_frame(void) {
    if (!nlater) return;
    double t = now_s();
    for (int i = 0; i < nlater; i++)
        if (later[i].at <= t) {
            uint32_t s = later[i].script;
            later[i--] = later[--nlater];
            fme_call_script(s, NULL, 0, 0);
        }
}

void fme_control_hold(int ctl, int on);   // fme_nvse_input.c
static int c_holdcontrol(const FMECall *c, double *r) {
    ARGS(1);
    fme_control_hold((int)a[0].u, 1);
    return 1;
}
static int c_releasecontrol(const FMECall *c, double *r) {
    ARGS(1);
    fme_control_hold((int)a[0].u, 0);
    return 1;
}
static int c_clamp(const FMECall *c, double *r) {
    ARGS(3);
    *r = a[0].f < a[1].f ? a[1].f : a[0].f > a[2].f ? a[2].f : a[0].f;
    return 1;
}
static int c_ftan(const FMECall *c, double *r) {
    ARGS(1);
    *r = tan((double)a[0].f * 3.14159265358979323846 / 180.0);
    return 1;
}
static int c_fsin(const FMECall *c, double *r) {
    ARGS(1);
    *r = sin((double)a[0].f * 3.14159265358979323846 / 180.0);
    return 1;
}
static int c_fcos(const FMECall *c, double *r) {
    ARGS(1);
    *r = cos((double)a[0].f * 3.14159265358979323846 / 180.0);
    return 1;
}
// FileExists "path" [folder]: a path under Data. On disk: 1 when it is a file and a file was asked for, or a folder
// and a folder was asked for (else 0). Not on disk, and a file asked for: 2 when one of the game's loaded archives
// holds it. Any letter case.
static int file_archived(const char *path) {   // path under Data, backslashes
    static const struct {
        const char *ext;
        uint16_t type;
    } types[] = {{"nif", 1},    {"egm", 1},    {"egt", 1},    {"kf", 1},      {"psa", 1},     {"tri", 1},
                 {"dds", 2},    {"fnt", 2},    {"psd", 2},    {"tai", 2},     {"tex", 2},     {"wav", 8},
                 {"lip", 0x10}, {"ogg", 0x10}, {"spt", 0x40}, {"ctl", 0x100}, {"dat", 0x100}, {"dlodsettings", 0x100},
                 {"xml", 0x100}};
    const char *dot = strrchr(path, '.');
    uint16_t type = 0;
    for (size_t i = 0; dot && i < sizeof types / sizeof types[0]; i++)
        if (!strcasecmp(dot + 1, types[i].ext)) type = types[i].type;
    if (!type) return 0;   // the kinds of file archives are searched for, as JIP has them
    // the game's own lookup: the path's two hashes (0xafd270), then each loaded archive of that kind
    // (list at *0x11f8160: {archive, next}; kinds at archive +0x180) asked for the file (Archive::FindFile 0xaf9bf0)
    uint32_t g = gstrdup(path), buf = gcalloc(1, 32), ha[3] = {g, buf, buf + 8};
    fx->call(0x00afd270u, 3, ha);
    int found = 0;
    for (uint32_t node = rds32(0x011f8160u); node && !found; node = rds32(node + 4)) {
        uint32_t archive = rds32(node);
        if (!archive || !(rds16(archive + 0x180) & type)) continue;
        uint32_t fa[5] = {buf, buf + 8, buf + 16, buf + 20, g};
        found = (fx->call_this(0x00af9bf0u, archive, 5, fa) & 0xff) != 0;
    }
    gfree(g);
    gfree(buf);
    return found;
}
static int c_fileexists(const FMECall *c, double *r) {
    ARGS(2);
    int want_folder = HAS(1) && a[1].u != 0;
    char w[600], rel[600];
    snprintf(w, sizeof w, "%s", a[0].s);
    for (char *q = w; *q; q++)
        if (*q == '\\') *q = '/';
    snprintf(rel, sizeof rel, "%s", w);
    char cur[1400];
    snprintf(cur, sizeof cur, "%s/Data", rt_game_dir);
    int found = 1;   // each part matched without regard to case
    for (char *save = NULL, *part = strtok_r(w, "/", &save); part && found; part = strtok_r(NULL, "/", &save)) {
        DIR *d = opendir(cur);
        struct dirent *de;
        found = 0;
        if (!d) break;
        while ((de = readdir(d)))
            if (!strcasecmp(de->d_name, part)) {
                size_t l = strlen(cur);
                snprintf(cur + l, sizeof cur - l, "/%s", de->d_name);
                found = 1;
                break;
            }
        closedir(d);
    }
    struct stat st;
    if (found && stat(cur, &st) == 0) {
        *r = (S_ISDIR(st.st_mode) != 0) == want_folder;
    } else if (!want_folder) {
        for (char *q = rel; *q; q++)
            if (*q == '/') *q = '\\';
        *r = file_archived(rel) ? 2 : 0;
    }
    if (fx->is_console()) fx->console_print("FileExists >> %g", *r);
    return 1;
}

// ---- game events: hits, health damage, shots ----
// Hooks in the game (hooks.txt) note what happened; the frame hook calls the handlers, on the game's main thread and
// outside the game's own work on the hit. Handlers are called on the actor (the target, or who fired):
//   SetOnHitEventHandler script add [target]          no arguments; the hit is read with GetHit*
//   SetOnHealthDamageEventHandler script add actor    damage, attacker (the player's HandleHealthDamage only, so far)
//   SetOnFireWeaponEventHandler script add [actor or weapon]   weapon (the player's shots only, so far)
// The last hit an actor took: Actor::GetLastHitData. HitData: attacker +0, target +4, projectile +8, location +0x10,
// health damage +0x14, the weapon's base damage +0x18, fatigue damage +0x1c, limb damage +0x20, weapon +0x30,
// flags +0x58 (layout: the fnv_decomp's MiddleHighProcess::SetLastHitData).
#include <pthread.h>
#define FNV_LAST_HIT 0x008a5270u   // Actor::GetLastHitData (thiscall)
typedef struct {
    uint32_t script, filter;
} EvHandler;
static EvHandler evh[EV_KINDS][128];
static int nevh[EV_KINDS];
typedef struct {
    int kind;
    uint32_t actor, other;
    float f;
} GameEv;
static GameEv evq[128];
static int nevq;
static unsigned ev_seen[5];
static int ev_needs_actor(int kind) {
    return kind == EV_HIT || kind == EV_HEALTH || kind == EV_FIRE || kind == EV_PROJ_IMPACT || kind == EV_USE_AID;
}
void fme_ev_hit_entry(CPU *c) {
    (void)c;
    ev_seen[3]++;
}   // Actor::HitMe entered at all
static pthread_mutex_t evmu = PTHREAD_MUTEX_INITIALIZER;
static void ev_push_raw(int kind, uint32_t actor_id, uint32_t other_id, float f) {
    if (!nevh[kind] || (ev_needs_actor(kind) && !actor_id)) return;
    pthread_mutex_lock(&evmu);
    if (nevq < 128) evq[nevq++] = (GameEv){kind, actor_id, other_id, f};
    pthread_mutex_unlock(&evmu);
}
static void ev_now_raw(CPU *c, int kind, uint32_t actor_id, uint32_t other_id, float f);
static void ev_now(CPU *c, int kind, uint32_t actor, uint32_t other, float f) {
    if (actor < 0x10000u) return;
    ev_now_raw(c, kind, FORM_ID(actor), other >= 0x10000u ? FORM_ID(other) : 0, f);
}
void fme_ev_hit(CPU *c) {   // Actor::HitMe past its hand-over to the task queue: [ebp-0x18] the actor
    uint32_t actor = rds32(c->ebp - 0x18);
    ev_seen[0]++;
    (void)actor;
}
// The hit itself: Actor::SetLastHitData(hit) is where the game files a hit on its target. The game clears that record
// again before the handlers run from the frame hook, so the hit is copied here, with its forms as IDs: attacker +0,
// target +4, projectile +8, weapon +0x30.
typedef struct {
    uint32_t actor;
    uint8_t d[0x60];
} HitCopy;
static HitCopy hits[64];
static int hit_next;
static uint32_t id_of(uint32_t f) {
    return f >= 0x10000 ? FORM_ID(f) : 0;
}
void fme_ev_hitdata(CPU *c) {
    uint32_t actor = c->ecx, hit = rds32(c->esp + 4);
    if (actor < 0x10000 || hit < 0x10000) return;
    ev_seen[4]++;
    pthread_mutex_lock(&evmu);
    HitCopy *h = NULL;
    uint32_t id = FORM_ID(actor);
    for (int i = 0; i < 64; i++)
        if (hits[i].actor == id) h = &hits[i];
    if (!h) {
        h = &hits[hit_next];
        hit_next = (hit_next + 1) & 63;
    }
    h->actor = id;
    memcpy(h->d, gp(hit), 0x60);
    uint32_t v;
    v = id_of(rds32(hit));
    memcpy(h->d, &v, 4);
    v = id_of(rds32(hit + 8));
    memcpy(h->d + 8, &v, 4);
    v = id_of(rds32(hit + 0x30));
    memcpy(h->d + 0x30, &v, 4);
    pthread_mutex_unlock(&evmu);
    vnv_critical(actor, hit);
    ev_now(c, EV_HIT, actor, 0, 0);
}
void fme_ev_health(CPU *c) {
    (void)c;
    ev_seen[1]++;
}   // Actor's health damage (0x898650) entered
// ...and about to return (0x8987e9: ebp-0x24 the actor, ebp+8 the attacker, ebp+0xc the damage): on Windows the handler
// runs inside the command that did the damage and reads the health after it
void fme_ev_health_done(CPU *c) {
    float d = rdsf(c->ebp + 0xc);
    ev_now(c, EV_HEALTH, rds32(c->ebp - 0x24), rds32(c->ebp + 8), d > 0 ? -d : d);
}
void fme_ev_fire(CPU *c) {
    ev_seen[2]++;
    ev_now(c, EV_FIRE, c->ecx, 0, 0);
}   // Actor::UseAmmo (0x8a89a0; the player's own version calls it): a round fired from a ranged weapon
static void ev_run(const GameEv *q, int i);
static void events_dispatch(void) {
    if (!nevq) return;
    GameEv q[128];
    int n;
    pthread_mutex_lock(&evmu);
    n = nevq;
    memcpy(q, evq, (size_t)n * sizeof *q);
    nevq = 0;
    pthread_mutex_unlock(&evmu);
    for (int i = 0; i < n; i++)
        ev_run(q, i);
}
// An event's handlers run at once, inside the game's own work on it, as on Windows: a hit before its damage is taken off,
// a shot before its round is used up, health damage once it is done. That needs the game's main thread (the frame hook's)
// and no handler already running; otherwise the event waits for the frame hook as before. The guest registers and the
// x87 / SSE state are put back afterwards: the game function goes on from where the hook found it.
static int ev_depth;
static void ev_now_raw(CPU *c, int kind, uint32_t actor_id, uint32_t other_id, float f) {
    {
        static int said;
        if (said < 12 && getenv("FME_ECHO_LOG")) {
            said++;
            fx->log("ev_now kind %d actor %08x handlers %d main %d depth %d", kind, actor_id, nevh[kind],
                    fme_game_thread_set && pthread_equal(pthread_self(), fme_game_thread), ev_depth);
        }
    }
    if (!nevh[kind] || (ev_needs_actor(kind) && !actor_id)) return;
    if (!fme_game_thread_set || !pthread_equal(pthread_self(), fme_game_thread) || ev_depth ||
        getenv("FME_EVENTS_LATE")) {
        ev_push_raw(kind, actor_id, other_id, f);
        return;
    }
    GameEv e = {kind, actor_id, other_id, f};
    CPU saved = *c;
    ev_depth++;
    ev_run(&e, 0);
    ev_depth--;
    *c = saved;
}
void fme_ev_menu_open(CPU *c, uint32_t menu_id) {
    (void)c;
    // Hook 0x7079a8 fires while the engine constructs the menu object, before InterfaceManager attaches
    // the menu tile tree. Handlers such as MCM Extender's OnPauseMenuOpen query StartMenu tiles, and
    // GetUIFloat on a not-yet-attached menu returns -999 (truthy in a failing early-return check). Queue
    // the event for the next frame hook so handlers see the opened menu.
    ev_push_raw(EV_MENU_OPEN, 0, menu_id, 0);
}
void fme_ev_menu_close(CPU *c, uint32_t menu_id) {
    int pending_open = 0;
    pthread_mutex_lock(&evmu);
    for (int i = 0; i < nevq; i++)
        if (evq[i].kind == EV_MENU_OPEN && evq[i].other == menu_id) {
            pending_open = 1;
            break;
        }
    pthread_mutex_unlock(&evmu);
    if (pending_open) {
        ev_push_raw(EV_MENU_CLOSE, 0, menu_id, 0);
        return;
    }
    ev_now_raw(c, EV_MENU_CLOSE, 0, menu_id, 0);
}
void fme_ev_proj_impact(CPU *c, uint32_t proj) {
    if (proj >= 0x10000u) ev_now_raw(c, EV_PROJ_IMPACT, FORM_ID(proj), 0, 0);
}
void fme_ev_crafting(CPU *c, uint32_t base_obj, int32_t count) {
    if (base_obj >= 0x10000u) ev_now_raw(c, EV_CRAFTING, 0, FORM_ID(base_obj), (float)count);
}
void fme_ev_loc_discover(CPU *c, uint32_t marker) {
    if (marker >= 0x10000u) ev_now_raw(c, EV_LOC_DISCOVER, 0, FORM_ID(marker), 0);
}
void fme_ev_use_aid(CPU *c) {
    uint32_t actor = c->ecx, item = rds32(c->esp + 4);
    if (actor >= 0x10000u && item >= 0x10000u) ev_now_raw(c, EV_USE_AID, FORM_ID(actor), FORM_ID(item), 0);
}
static void ev_run(const GameEv *q, int i) {
    {
        int kind = q[i].kind;
        uint32_t actor = q[i].actor ? fx->lookup_form(q[i].actor) : 0;
        if (ev_needs_actor(kind) && !actor) return;
        double args[2];
        int na = 0;
        uint32_t weapon = 0, extra_filter = 0;
        if (kind == EV_HEALTH) {
            args[0] = q[i].f;
            args[1] = q[i].other;
            na = 2;
        } else if (kind == EV_FIRE) {
            weapon = fme_equipped_object(actor, 5);
            args[0] = weapon ? FORM_ID(weapon) : 0;
            na = 1;
            extra_filter = weapon ? FORM_ID(weapon) : 0;
        } else if (kind == EV_MENU_OPEN || kind == EV_MENU_CLOSE) {
            args[0] = (double)q[i].other;
            na = 1;
            extra_filter = q[i].other;
        } else if (kind == EV_PROJ_IMPACT) {
            uint32_t base = rds32(actor + 0x20u);
            extra_filter = base >= 0x10000u ? FORM_ID(base) : 0;
        } else if (kind == EV_CRAFTING) {
            args[0] = (double)q[i].other;
            args[1] = (double)q[i].f;
            na = 2;
            extra_filter = q[i].other;
        } else if (kind == EV_LOC_DISCOVER) {
            args[0] = (double)q[i].other;
            na = 1;
            extra_filter = q[i].other;
        } else if (kind == EV_USE_AID) {
            args[0] = (double)q[i].other;
            na = 1;
            extra_filter = q[i].other;
        }
        static int said;
        if (said < 40 && getenv("FME_ECHO_LOG")) {
            said++;
            const uint8_t *hd = NULL;
            for (int k = 0; k < 64; k++)
                if (hits[k].actor == q[i].actor) hd = hits[k].d;
            uint32_t att = 0, fl = 0, loc = 0;
            float dmg = 0;
            if (hd) {
                memcpy(&att, hd, 4);
                memcpy(&dmg, hd + 0x14, 4);
                memcpy(&fl, hd + 0x58, 4);
                memcpy(&loc, hd + 0x10, 4);
            }
            static const char *const ev_names[EV_KINDS] = {
                "hit",      "health damage", "shot",     "menu open", "menu close",
                "proj imp", "crafting",      "discover", "use aid",
            };
            fx->log(
                "event %s on %08X: amount %g, other %08X, weapon %08X; its last hit: attacker %08X, damage %g, location %d, flags %x",
                ev_names[kind], q[i].actor, q[i].f, q[i].other,
                weapon ? FORM_ID(weapon) : 0, att, dmg, (int)loc, fl);
        }
        for (int h = 0; h < nevh[kind]; h++) {
            uint32_t f = evh[kind][h].filter;
            if (f && f != q[i].actor && !(extra_filter && f == extra_filter)) continue;
            fme_call_script(evh[kind][h].script, args, na, actor);
        }
    }
}
static void ev_set(int kind, uint32_t id, uint32_t filter, int add) {
    int at = -1;
    for (int i = 0; i < nevh[kind]; i++)
        if (evh[kind][i].script == id && evh[kind][i].filter == filter) at = i;
    if (add) {
        if (at < 0 && nevh[kind] < 128) evh[kind][nevh[kind]++] = (EvHandler){id, filter};
    } else if (at >= 0)
        evh[kind][at] = evh[kind][--nevh[kind]];
}
static int ev_handler(const FMECall *c, double *r,
                      int kind) {   // script, set (1) or remove (0), an actor or a form list of them
    ARGS(3);
    if (!a[0].u) return 1;
    uint32_t id = FORM_ID(a[0].u), f = HAS(2) ? a[2].u : 0;
    int add = a[1].u != 0;
    if (f && rds8(f + 4) == 85) {
        for (uint32_t m = f + 0x18; m; m = rds32(m + 4))
            if (rds32(m)) ev_set(kind, id, FORM_ID(rds32(m)), add);
    } else
        ev_set(kind, id, f ? FORM_ID(f) : 0, add);
    *r = 1;
    return 1;
}
static int c_onhit(const FMECall *c, double *r) {
    return ev_handler(c, r, EV_HIT);
}
static int c_onhealth(const FMECall *c, double *r) {
    return ev_handler(c, r, EV_HEALTH);
}
static int c_onfire(const FMECall *c, double *r) {
    return ev_handler(c, r, EV_FIRE);
}
static int c_onmenuopen(const FMECall *c, double *r) {
    ARGS(3);
    if (!a[0].u) return 1;
    ev_set(EV_MENU_OPEN, FORM_ID(a[0].u), HAS(2) ? a[2].u : 0, a[1].u != 0);
    *r = 1;
    return 1;
}
static int c_onmenuclose(const FMECall *c, double *r) {
    ARGS(3);
    if (!a[0].u) return 1;
    ev_set(EV_MENU_CLOSE, FORM_ID(a[0].u), HAS(2) ? a[2].u : 0, a[1].u != 0);
    *r = 1;
    return 1;
}
static int c_onprojimpact(const FMECall *c, double *r) {
    return ev_handler(c, r, EV_PROJ_IMPACT);
}
static int c_oncrafting(const FMECall *c, double *r) {
    ARGS(2);
    if (!a[0].u) return 1;
    ev_set(EV_CRAFTING, FORM_ID(a[0].u), 0, a[1].u != 0);
    *r = 1;
    return 1;
}
static int c_onlocdiscover(const FMECall *c, double *r) {
    ARGS(2);
    if (!a[0].u) return 1;
    ev_set(EV_LOC_DISCOVER, FORM_ID(a[0].u), 0, a[1].u != 0);
    *r = 1;
    return 1;
}
static int c_onuseaid(const FMECall *c, double *r) {
    return ev_handler(c, r, EV_USE_AID);
}
static void ret_raw_id(double *r, uint32_t id);
static int c_projimpactref(const FMECall *c, double *r) {
    uint32_t id = 0;
    if (c->this_obj >= 0x10000u) {
        uint32_t imp = rds32(c->this_obj + 0x88u);
        uint32_t refr = imp >= 0x10000u ? rds32(imp) : 0;
        if (refr >= 0x10000u) id = FORM_ID(refr);
    }
    ret_raw_id(r, id);
    return 1;
}
static const uint8_t *last_hit(const FMECall *c) {
    if (!is_actor(c->this_obj)) return NULL;
    uint32_t id = FORM_ID(c->this_obj);
    for (int i = 0; i < 64; i++)
        if (hits[i].actor == id) return hits[i].d;
    return NULL;
}
static uint32_t hit_u32(const FMECall *c, int off) {
    const uint8_t *h = last_hit(c);
    uint32_t v = 0;
    if (h) memcpy(&v, h + off, 4);
    return v;
}
static float hit_f(const FMECall *c, int off) {
    const uint8_t *h = last_hit(c);
    float v = 0;
    if (h) memcpy(&v, h + off, 4);
    return v;
}
static void ret_raw_id(double *r, uint32_t id) {
    uint64_t v = id;
    memcpy(r, &v, 8);
}
static int c_hitattacker(const FMECall *c, double *r) {
    ret_raw_id(r, hit_u32(c, 0));
    return 1;
}
static int c_hitweapon(const FMECall *c, double *r) {
    ret_raw_id(r, hit_u32(c, 0x30));
    return 1;
}
static int c_hitprojectile(const FMECall *c, double *r) {
    ret_raw_id(r, hit_u32(c, 8));
    return 1;
}
static int c_hithealth(const FMECall *c, double *r) {
    *r = hit_f(c, 0x14);
    return 1;
}
static int c_hitbase(const FMECall *c, double *r) {
    *r = hit_f(c, 0x18);
    return 1;
}
static int c_hitfatigue(const FMECall *c, double *r) {
    *r = hit_f(c, 0x1c);
    return 1;
}
static int c_hitlimb(const FMECall *c, double *r) {
    *r = hit_f(c, 0x20);
    return 1;
}
static int
c_hitflag(const FMECall *c,
          double *r) {   // 1: a critical hit (flag 4), 2: a killing one (0x10); others the bit of that number
    ARGS(1);
    uint32_t fl = hit_u32(c, 0x58), n = a[0].u;
    *r = (fl & (n == 1 ? 0x4u : n == 2 ? 0x10u : n < 32 ? 1u << n : 0)) != 0;
    return 1;
}

// SetWeaponOut on/off (on an actor): the weapon drawn or put away (Actor::SetWantsWeaponOut 0x8a6840)
static int c_setweaponout(const FMECall *c, double *r) {
    ARGS(1);
    if (!is_actor(c->this_obj)) return 1;
    uint32_t on = a[0].u != 0;
    fx->call_this(0x008a6840u, c->this_obj, 1, &on);
    return 1;
}
// GetAshPileSource (on an ash pile, an activator): the actor it was. The pile keeps it in its extra data of type 0x89,
// at +0xc.
static int c_getashpilesource(const FMECall *c, double *r) {
    *r = 0;
    uint32_t ref = c->this_obj, base = ref >= 0x10000 ? rds32(ref + 0x20) : 0;
    if (!base || rds8(base + 4) != 21) return 1;   // base form: an activator
    uint32_t type = 0x89, x = fx->call_this(0x00410220u, ref + 0x44, 1, &type), src = x ? rds32(x + 0xc) : 0;
    if (src >= 0x10000) ret_id(r, src);
    return 1;
}
// GetDroppedRefs (on an actor): an array of the references the actor has dropped (its extra data of type 0x3a: a list
// {reference, next} at +0xc); nothing when there are none
static int c_getdroppedrefs(const FMECall *c, double *r) {
    *r = 0;
    if (!is_actor(c->this_obj)) return 1;
    uint32_t type = 0x3a, x = fx->call_this(0x00410220u, c->this_obj + 0x44, 1, &type), id = 0;
    for (uint32_t node = x ? x + 0xc : 0; node; node = rds32(node + 4)) {
        uint32_t ref = rds32(node);
        if (ref < 0x10000) continue;
        if (!id) id = fme_arr_new(ARR_ARRAY, mod_of(c));
        Val v = {.type = V_FORM, .form = FORM_ID(ref)};
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}

// ---- the quick batch for Just Assorted Mods: StopSound, FakeScriptEvent, DisableScriptedActivate (JIP),
// ToggleDisableSaves, GetActorValueAlt (JohnnyGuitar), ySIGetTagTrait (ySI). Behaviour as their sources read; the
// code is this port's own.
#define XD_SCRIPT 0x0d               // ExtraScript: the Script at +0xc, its variables (ScriptEventList) at +0x10
#define FNV_EVENTLIST_MARK 0x005a8e20u   // ScriptEventList: marks an event (filter form, mask) (thiscall, bool)
static uint32_t extra_of(uint32_t list, uint32_t type) {
    return list ? fx->call_this(0x00410220u, list, 1, &type) : 0;   // BaseExtraList::GetExtraData
}
// StopSound sound [ref]: every playing instance of the sound (on that reference's 3D only, with one) is told to stop:
// its state flags (BSGameSound +0xc) get the "stopping" state in place of whatever it was in
static int snd_stop(uint32_t key, uint32_t gs, void *u) {
    if (snd_on_ref(key, gs, u)) wrs32(gs + 0x10, (rds32(gs + 0x10) & ~0xf0u) | 0x10u);
    return 0;
}
static int c_stopsound(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ref = HAS(1) ? a[1].u : 0;
    if (!a[0].u) return 1;
    if (ref) {
        uint32_t rs = rds32(ref + 0x64);
        if (!rs || !rds32(rs + 0x14)) return 1;
    }
    snd_each(a[0].u, snd_stop, &ref);
    return 1;
}
// FakeScriptEvent event [filter form] on a reference: its script is told the event happened, as the game marks it
// (OnAdd, OnEquip, OnDrop...: the game's own events by NVSE's names). An inventory reference's stack is the one told.
// 1 when the script took it.
uint32_t fme_game_event_mask(const char *name);   // fme_expr.c
uint32_t fme_invref_stack_list(uint32_t ref);      // fme_nvse_refs.c
static int c_fakescriptevent(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ref = c->this_obj, mask = fme_game_event_mask(a[0].s);
    if (!ref || !mask) return 1;
    uint32_t list = fme_invref_stack_list(ref);
    uint32_t xs = extra_of(list ? list : ref + 0x44, XD_SCRIPT), events = xs ? rds32(xs + 0x10) : 0;
    if (!events) return 1;
    uint32_t q[2] = {HAS(1) ? a[1].u : 0, mask};
    *r = (fx->call_this(FNV_EVENTLIST_MARK, events, 2, q) & 0xff) != 0;
    return 1;
}
// DisableScriptedActivate disable on a reference: the Activate calls in its script's OnActivate block (event 2) are
// swapped with one of JIP's empty commands (0x2215) and back, in the compiled script itself (so for every reference
// with that script, as in JIP). The default activation then doesn't happen while the block still runs.
static int c_disablescriptedactivate(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ref = c->this_obj, xs = ref ? extra_of(ref + 0x44, XD_SCRIPT) : 0;
    if (!xs || !rds32(xs + 0x10) || !rds32(xs + 0xc)) return 1;
    uint32_t sc = rds32(xs + 0xc), data = rds32(sc + 0x30), len = rds32(sc + 0x20);
    uint16_t from = a[0].u ? 0x100d : 0x2215, to = a[0].u ? 0x2215 : 0x100d;
    int in = 0;
    for (uint32_t p = 4; data && p + 4 <= len;) {
        uint32_t op = rds16(data + p), ln = rds16(data + p + 2);
        if (op == 0x10) in = p + 6 <= len && rds16(data + p + 4) == 2;
        else if (op == 0x11) {
            if (in) break;
        } else if (op == 0x1c) {   // reference.command: the command follows the reference's index
            p += 4;
            if (p + 4 > len) break;
            op = rds16(data + p);
            ln = rds16(data + p + 2);
        }
        if (in && op == from) {
            wrs16(data + p, to);
            *r += 1;
        }
        p += 4 + ln;
    }
    if (getenv("FME_ECHO_LOG")) fx->log("DisableScriptedActivate %u: %g swapped", a[0].u, *r);
    *r = 0;
    return 1;
}
// ToggleDisableSaves disable [kinds, default all 31]: while any mod has saving turned off for a kind of save, saves
// of that kind are refused, as when the game can't save. Kinds: 1 normal (the pause menu's, and a plain save with no
// other kind), 2 auto, 4 system, 8 forced, 16 quick. Kept per mod: the first kinds a mod gives stand until it turns
// saving back on; all of them are forgotten on a load or a new game. Returns 1.
static struct {
    uint8_t mod;
    uint32_t kinds;
} nosave[256];
static int n_nosave;
static void fme_ttw_util_reset(void);
static void reset_native_state(void);
void fme_nosave_reset(void) {
    reset_native_state();
    itr_door_update(1);
    n_nosave = 0;
    fme_ttw_util_reset();
    vnv_reset();
}
static int saves_blocked(uint32_t kinds) {
    for (int i = 0; i < n_nosave; i++)
        if (kinds ? (nosave[i].kinds & kinds) : (nosave[i].kinds & 1)) return 1;
    return 0;
}
static int c_toggledisablesaves(const FMECall *c, double *r) {
    ARGS(2);
    uint8_t mod = mod_of(c);
    uint32_t kinds = HAS(1) ? a[1].u : 31;
    int i = 0;
    while (i < n_nosave && nosave[i].mod != mod) i++;
    if (a[0].u) {
        if (i == n_nosave && n_nosave < 256) nosave[n_nosave++] = (typeof(nosave[0])){mod, kinds};
    } else if (i < n_nosave)
        nosave[i] = nosave[--n_nosave];
    *r = 1;
    return 1;
}
// hooks.txt: BGSSaveLoadManager::SaveGame (0x8503b0) right after it asks CanSave: what kind of save this is, from its
// own locals (system at ebp-9, quick at ebp-0x232, auto at ebp-0x231; forced: the manager's +0x10)
int fme_save_refused(CPU *c) {
    if (!n_nosave) return 0;
    uint32_t bp = c->ebp, mgr = rds32(bp - 0x344);
    uint32_t kinds = (rds8(bp - 9) ? 4u : 0) | (rds8(bp - 0x232) ? 16u : 0) | (rds8(bp - 0x231) ? 2u : 0) |
                     (mgr && rds8(mgr + 0x10) ? 8u : 0);
    return saves_blocked(kinds);
}
int fme_menu_save_refused(void) {   // the pause menu's Save (StartMenu, 0x7cbdcc): a normal save
    return n_nosave && saves_blocked(1);
}
// the "Quicksaving..." message (0x8509c7, Interface::ShowMessage's arguments on the stack): a refused quick save
// says what a refused save says (the setting at 0x11d2364, sCantSaveNow) with that message's icon
void fme_quicksave_message(CPU *c) {
    if (!n_nosave || !saves_blocked(16)) return;
    wrs32(c->esp, rds32(0x011d2364u + 4));
    wrs32(c->esp + 8, 0x010208a0u);
}
// GetActorValueAlt av-number on an actor: the game's GetActorValue, given the actor value by its number
static int c_getactorvaluealt(const FMECall *c, double *r) {
    *r = 0;
    uint32_t res = gcalloc(1, 8);
    if (!res) return 1;
    uint32_t q[8] = {c->params, c->script_data, c->this_obj, c->containing_obj,
                     c->script, c->locals,      res,         c->opcode_offset_ptr};
    fx->call(0x005bd8a0u, 8, q);   // the game's GetActorValue (its own arguments are read the same way)
    *r = rdsd(res);
    gfree(res);
    return 1;
}
// ySIGetTagTrait trait [item] (ySI, Sorting and Icons): an item's sorting tag or icon file from ySI's own data. ySI
// isn't on the Mac and its data isn't read: no item has a tag, so it is "" (mods check IsPluginInstalled "yUI" first)
static int c_ysigettagtrait(const FMECall *c, double *r) {
    *r = fme_str_new("", mod_of(c));
    return 1;
}

// ---- Project Nevada (pn_nvse.dll) -----------------------------------------------------------------
// A guest pointer a command is about to follow: never the null page and never outside the low end of the 4 GiB guest
// window (the image and the game heap both live well inside these bounds). Every read of the game's own structures
// goes through it, so a stale or malformed pointer answers 0 instead of taking the process down.
static int ptr_ok(uint32_t p) {
    return p > 0x10000 && p < 0xFF000000;
}
int fme_shader_loader, fme_lod_flicker_fix, fme_allow_unsafe_shaders;
// Only staged shader packs with a native provider may be enabled. The
// particle provider covers the larger vertex layout, packing and soft draw pass.
int fme_depth_resolve, fme_vp_terrain, fme_vp_particles;
int fme_local_map_res;
static _Atomic int early_render_loaded;
static pthread_mutex_t render_config_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t shader_mutex = PTHREAD_MUTEX_INITIALIZER;
static void fme_early_render_config_init(void);
int fme_third_person_aim_blend = -1;
int fme_lod_use_specular, fme_hnvse_merge_regions, fme_moonlight_phase;
int fme_jip_ignore_dtdr, fme_jip_proj_impact_dmg;
int fme_jg_no_muzzle_cooldown;
int fme_weightless_worn_armor, fme_weightless_worn_pa, fme_npc_diff_fix, fme_skip_intro_video;
int fme_crouch_equip, fme_burst_casings, fme_npc_casings;
static int fme_vats_shift_filter, fme_vats_hide_friendly;
static uint32_t fme_killcam_mask;
int fme_vats_stop_burst;
static int fme_vats_stop_follow, fme_vats_dequeue_disarm;
static int fme_player_melee_no_scale, fme_player_ranged_no_scale;
int fme_itr_kill_actor_xp_fix, fme_itr_los_crash_fix, fme_itr_slowmo_physics_fix;
int fme_itr_vats_projectile_fix, fme_itr_armor_dtdr_fix, fme_itr_combat_item_timer_fix;
static uint32_t fme_last_combat_xp_ms;
// Phase 4 batch 2 session state (set by the hooks / handlers below; cleared on every load).
static uint32_t fme_recent_combat_ms;
static int fme_breath_underwater;
static int fme_vats_menu_pressed, fme_vats_controller_lt;
static int itr_door_distance = 140, itr_door_timeout = 8000;
int fme_itr_save_size, fme_itr_lockpick_karma, fme_itr_door_pinch;
int fme_itr_door_ownership, fme_itr_music_reset, fme_itr_detection_guard;
int fme_itr_pathing_guard, fme_itr_navmesh_guard, fme_itr_havok_guard;
int fme_viewmodel_shading_fix, fme_high_res_water_fog, fme_high_res_screens, fme_moonlight_nvse;
int fme_climate_control, fme_cloud_upgrade, fme_diamove;
int fme_extra_cameras = 1;
static struct { char name[64]; uint32_t cam; } extra_cams[16];
static uint32_t extra_cam_culler;
static uint32_t grt_culling_proc;
static int in_extra_camera_render;
static float fme_moon_mult[5] = {0.0f, 0.33f, 0.5f, 0.9f, 1.0f};
static float fme_cloud_speed = 100.0f, fme_cloud_max_speed = 5.0f, fme_cloud_volatility = 5.0f;
static float fme_cloud_sub_speed[4] = {0.2f, 1.0f, 0.7f, 0.3f};
static float fme_cloud_sub_volatility[4] = {0.2f, 0.3f, 0.4f, 0.5f};
static float fme_cloud_phase[4];
static int fme_dia_turn_frames = 25, fme_dia_disable_spine_turn = 1, fme_dia_frame_state;
static int early_phase4_loaded;
static pthread_mutex_t phase4_config_mutex = PTHREAD_MUTEX_INITIALIZER;
static int n_hnvse_merges;

typedef struct {
    char name[0x100];
    uint32_t guest_ptr;
} LooseShaderEntry;
static LooseShaderEntry *loose_shaders;
static int n_loose_shaders, cap_loose_shaders, n_loose_loaded, n_loose_skipped;
static LooseShaderEntry *shader_cache_find(const char *name) {
    for (int i = 0; i < n_loose_shaders; i++)
        if (!strcasecmp(loose_shaders[i].name, name)) return &loose_shaders[i];
    return NULL;
}
static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int shader_check_compat(const char *name, const uint8_t *buf, size_t len, const char **skip_reason) {
    *skip_reason = NULL;
    if (len < 8 || len > 262144 || (len & 3) != 0) {
        *skip_reason = "invalid shader size";
        return 0;
    }
    size_t nlen = strlen(name);
    int is_vs = nlen >= 4 && !strcasecmp(name + nlen - 4, ".vso");
    int is_ps = nlen >= 4 && !strcasecmp(name + nlen - 4, ".pso");
    if (!is_vs && !is_ps) {
        *skip_reason = "unsupported shader extension";
        return 0;
    }
    uint32_t ver = rd_le32(buf);
    uint16_t hi = (uint16_t)(ver >> 16);
    uint16_t lo = (uint16_t)(ver & 0xffffu);
    // Both shaderpackage019.sdp and LOD Flicker Fix contain ps_2_x (2.1).
    if (is_vs) {
        if (hi != 0xfffeu || (lo != 0x0101u && lo != 0x0200u && lo != 0x0300u)) {
            *skip_reason = "invalid vertex shader header";
            return 0;
        }
    } else if (hi != 0xffffu ||
               !((lo >= 0x0101u && lo <= 0x0104u) || lo == 0x0200u || lo == 0x0201u || lo == 0x0300u)) {
        *skip_reason = "invalid pixel shader header";
        return 0;
    }
    if (rd_le32(buf + len - 4) != 0x0000ffffu) {
        *skip_reason = "missing END token";
        return 0;
    }
    const char *dep_reason = NULL;
    if (!fme_depth_resolve && (!strcasecmp(name, "ISDOF.pso") || !strcasecmp(name, "ISDOF.vso")))
        dep_reason = "DepthResolve (ISDOF)";
    int has_ctab = 0;
    size_t pos = 4;
    while (pos + 4 <= len - 4) {
        uint32_t tok = rd_le32(buf + pos);
        if ((tok & 0xffffu) != 0xfffeu) break;
        size_t cnt = (tok >> 16) & 0x7fffu;
        if (cnt > (len - 4 - pos - 4) / 4) {
            *skip_reason = "truncated comment record";
            return 0;
        }
        size_t next = pos + 4 + cnt * 4;
        if (cnt >= 1 && memcmp(buf + pos + 4, "CTAB", 4) == 0) {
            has_ctab = 1;
            size_t base = pos + 8;
            if (next - base < 28 || rd_le32(buf + base) != 28) {
                *skip_reason = "malformed CTAB header";
                return 0;
            }
            uint32_t nconst = rd_le32(buf + base + 12);
            uint32_t cinfo_off = rd_le32(buf + base + 16);
            if ((nconst && cinfo_off < 28) || cinfo_off > next - base) {
                *skip_reason = "malformed CTAB constant table";
                return 0;
            }
            size_t cinfo = base + cinfo_off;
            if ((size_t)nconst > (next - cinfo) / 20) {
                *skip_reason = "malformed CTAB constant table";
                return 0;
            }
            for (uint32_t i = 0; i < nconst; i++) {
                size_t o = cinfo + (size_t)i * 20;
                uint32_t name_off = rd_le32(buf + o);
                uint16_t regidx = (uint16_t)(buf[o + 6] | ((uint16_t)buf[o + 7] << 8));
                if (name_off < 28 || (size_t)name_off >= next - base) {
                    *skip_reason = "malformed CTAB constant name";
                    return 0;
                }
                size_t npos = base + name_off;
                size_t maxn = next - npos;
                const char *cn = (const char *)(buf + npos);
                if (!*cn || !memchr(cn, 0, maxn)) {
                    *skip_reason = "unterminated CTAB constant name";
                    return 0;
                }
                // Record the first *unmet* requirement. A provided constant
                // must not mask a later dependency in the same CTAB.
                if (dep_reason) continue;
                if (!fme_depth_resolve && !strcasecmp(cn, "DepthParams"))
                    dep_reason = "DepthResolve (DepthParams)";
                else if (!fme_vp_terrain && !strcasecmp(cn, "LandLODSpec"))
                    dep_reason = "VanillaPlusTerrain (LandLODSpec)";
                else if (!fme_vp_terrain && !strcasecmp(cn, "LandSpec"))
                    dep_reason = "VanillaPlusTerrain (LandSpec)";
                else if (!fme_vp_terrain && !strcasecmp(cn, "EyePosition") &&
                         hi == 0xfffeu && !strncasecmp(name, "SLS2", 4))
                    dep_reason = "VanillaPlusTerrain (SLS2 VS)";
                else if (!fme_vp_particles) {
                    if (!strcasecmp(cn, "DepthConstants") || !strcasecmp(cn, "SoftScaleAndScreenSize"))
                        dep_reason = "VanillaPlusParticles (soft depth)";
                    else if (!strcasecmp(cn, "Size") && regidx == 41 && !strncasecmp(name, "NOLIGHT", 7))
                        dep_reason = "VanillaPlusParticles (Size c41)";
                    else if ((!strcasecmp(cn, "WorldViewProjMatrix") || !strcasecmp(cn, "Falloff")) &&
                             hi == 0xfffeu && !strncasecmp(name, "NOLIGHT", 7))
                        dep_reason = "VanillaPlusParticles (NOLIGHT VS)";
                }
            }
        }
        pos = next;
    }
    if (!dep_reason && !fme_vp_particles && hi == 0xffffu && lo >= 0x0300u && !strncasecmp(name, "NOLIGHT", 7))
        dep_reason = "VanillaPlusParticles (NOLIGHT ps_3_0)";
    if (fme_allow_unsafe_shaders) return 1;
    if (dep_reason) {
        *skip_reason = dep_reason;
        return 0;
    }
    if (!has_ctab && !fme_lod_flicker_fix) {
        *skip_reason = "LODFlickerFix Reverse-Z disabled";
        return 0;
    }
    return 1;
}
static uint32_t shader_load(const char *name);
uint32_t fme_shader_get(uint32_t name_va) {
    fme_early_render_config_init();
    if (!fme_shader_loader || !ptr_ok(name_va) || !rt_game_dir[0]) return 0;
    const char *name = (const char *)gp(name_va);
    if (!name) return 0;
    size_t name_len = 0;
    while (name_len < 0x100u && name[name_len]) name_len++;
    if (name_len == 0 || name_len >= 0x100u || strchr(name, '/') || strchr(name, '\\') ||
        strchr(name, ':') || strstr(name, ".."))
        return 0;
    if (name_len <= 4 || (strcasecmp(name + name_len - 4, ".pso") &&
                          strcasecmp(name + name_len - 4, ".vso"))) return 0;
    // Shader lookups also run on loading threads. Publish only complete guest objects.
    pthread_mutex_lock(&shader_mutex);
    LooseShaderEntry *entry = shader_cache_find(name);
    if (!entry && n_loose_shaders == cap_loose_shaders) {
        int cap = cap_loose_shaders ? cap_loose_shaders * 2 : 32;
        LooseShaderEntry *more = realloc(loose_shaders, (size_t)cap * sizeof *loose_shaders);
        if (more) {
            loose_shaders = more;
            cap_loose_shaders = cap;
        }
    }
    if (!entry && n_loose_shaders < cap_loose_shaders) {
        entry = &loose_shaders[n_loose_shaders++];
        memcpy(entry->name, name, name_len + 1);
        entry->guest_ptr = shader_load(name); // Cache misses as well as overrides.
    }
    uint32_t shader = entry ? entry->guest_ptr : 0;
    pthread_mutex_unlock(&shader_mutex);
    return shader;
}
static uint32_t shader_load(const char *name) {
    char path[1700];
    snprintf(path, sizeof path, "%s/Data/Shaders/Loose/%s", rt_game_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 0;
    }
    long fl = ftell(f);
    if (fl < 0 || (unsigned long)fl > 262144) {
        fclose(f);
        n_loose_skipped++;
        if (fx && fx->log) fx->log("shader loader: skipped %s (shader too large)", name);
        return 0;
    }
    size_t len = (size_t)fl;
    rewind(f);
    uint8_t *buf = malloc(len ? len : 1);
    if (!buf) {
        fclose(f);
        return 0;
    }
    if (len && fread(buf, 1, len, f) != len) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);
    const char *reason = "invalid shader";
    if (!shader_check_compat(name, buf, len, &reason)) {
        free(buf);
        n_loose_skipped++;
        if (fx && fx->log && (n_loose_skipped <= 3 || getenv("FME_SHADER_TRACE")))
            fx->log("shader loader: skipped %s (%s)", name, reason ? reason : "incompatible");
        return 0;
    }
    uint32_t g = gcalloc(1, 0x104u + (uint32_t)len);
    if (!g) {
        free(buf);
        return 0;
    }
    snprintf((char *)gp(g), 0x100, "%s", name);
    wrs32(g + 0x100u, (uint32_t)len);
    memcpy(gp(g + 0x104u), buf, len);
    free(buf);
    n_loose_loaded++;
    if (fx && fx->log && (n_loose_loaded <= 8 || getenv("FME_SHADER_TRACE")))
        fx->log("shader loader: loaded Data/Shaders/Loose/%s (%u bytes)", name, (unsigned)len);
    return g;
}
uint32_t fme_lff_zfunc(uint32_t val) {
    static const uint32_t map[9] = {0, 1, 5, 3, 7, 2, 6, 4, 8};
    return (val >= 1 && val <= 8) ? map[val] : val;
}
void fme_lff_proj_ortho(uint32_t renderer, uint32_t frustum) {
    fme_early_render_config_init();
    if (!fme_lod_flicker_fix || !ptr_ok(renderer) || !ptr_ok(frustum)) return;
    float v = rdsf(renderer + 0x9e8u);
    wrsf(renderer + 0x9e8u, -v);
    wrsf(renderer + 0x9f8u, v * rdsf(frustum + 0x14u));
}
void fme_lff_proj_persp(uint32_t renderer, uint32_t frustum) {
    fme_early_render_config_init();
    if (!fme_lod_flicker_fix || !ptr_ok(renderer) || !ptr_ok(frustum)) return;
    float far_p = rdsf(frustum + 0x14u);
    if (far_p == 0.0f) return;
    float zt = rdsf(renderer + 0x9f8u);
    wrsf(renderer + 0x9e8u, zt / far_p);
    wrsf(renderer + 0x9f8u, -zt);
}

// ---- Phase 5A: native Depth Resolve (RESZ path) ------------------------------------------------
// Port of Depth Resolve 1.3.1's RESZ branch (Depth Resolve - NVSE 93991). The other branch uses
// NvAPI_D3D9_StretchRectEx, which this platform does not have; mtld3d's CheckDeviceFormat(RESZ)
// returns D3D_OK and its SetTexture + point-size RESZ resolve is implemented, so the RESZ path is
// the one we run (the Windows plugin picks the same branch whenever RESZ is available).
//
// The native pieces are:
//   * ISDOF's DepthParams float4 c2: (-100000000, near, far - near, near * far), written after the
//     engine's ImageSpaceEffectDepthOfField::UpdateParams() has run (0xBD66C0).
//   * A lazily created INTZ texture (IDirect3DTexture9 + the engine's BSD3DTexture wrapper).
//   * ImageSpaceManager::GetDepthTexture (0xB54090) returns that texture.
//   * ResolveDepth inserts the RESZ point draw around BSShaderAccumulator's water passes.
// The hook-side entry points below are called from hooks.txt.
int fme_dr_in_update;
static int fme_dr_trace_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *v = getenv("FME_DEPTH_TRACE");
        enabled = v && *v && strcmp(v, "0");
    }
    return enabled && fx && fx->log;
}
static uint32_t fme_dr_intz;
static uint32_t fme_dr_scratch;  // zero point (12 bytes) and saved POINTSIZE (4 bytes)

static uint32_t fme_dr_new_texture_data(uint32_t tex, uint32_t d3dtex) {
    uint32_t data = gcalloc(1, 0x6cu);
    if (!data) return 0;
    uint32_t aa[2] = {tex, rds32(0x11c73b4u)};
    fx->call_this(0xe8a260u, data, 2, aa);   // NiDX9TextureData constructor(texture, renderer)
    wrs32(data + 0x64u, d3dtex);
    uint32_t vt = rds32(data), fn = vt ? rds32(vt + 44u * 4u) : 0;
    if (fn) {
        uint32_t a1 = d3dtex;
        fx->call_this(fn, data, 1, &a1);     // NiDX9TextureData::InitializeFromD3DTexture
    }
    return data;
}

static uint32_t fme_dr_new_texture(void) {
    // NiTexture's width and height slots are pure virtual. VATS queries
    // both when binding the DoF input. Reuse the engine's NiSourceTexture
    // accessors, which read rendererData + 0x0c/0x10. Keep their fallback
    // pointers at +0x38/+0x3c null if rendererData is ever detached.
    const uint32_t size = 0x40, slots = 41;
    uint32_t tex = gcalloc(1, size + slots * 4);
    if (!tex) return 0;
    fx->call_this(0xa5c200u, tex, 0, NULL); // NiObjectNET constructor
    uint32_t vt = tex + size;
    for (uint32_t i = 0; i < slots; i++)
        wrs32(vt + 4 * i, rds32(0x109b944u + 4 * i));
    wrs32(vt + 37 * 4, 0xa5f940u);
    wrs32(vt + 38 * 4, 0xa5f970u);
    wrs32(tex, vt);
    wrs32(tex + 0x18u, 6u); // PIX_DEFAULT
    wrs32(tex + 0x1cu, 3u); // ALPHA_DEFAULT
    wrs32(tex + 0x20u, 2u); // MIP_DEFAULT
    fx->call_this(0xa5f7b0u, tex, 0, NULL); // AddTextureToList
    return tex;
}

static uint32_t fme_dr_get_intz(uint32_t w, uint32_t h) {
    if (fme_dr_intz) return fme_dr_intz;
    uint32_t renderer = rds32(0x11c73b4u);
    if (!renderer) return 0;
    if (!w || !h) {
        w = fx->call_this(0xb6c1a0u, renderer, 0, NULL);
        h = fx->call_this(0xb6c1d0u, renderer, 0, NULL);
    }
    if (!w || !h) return 0;
    uint32_t device = rds32(renderer + 0x288u);
    if (!device) return 0;
    uint32_t out = gcalloc(1, 4);
    if (!out) return 0;
    uint32_t ca[9] = {device, w, h, 1u, 2u /* D3DUSAGE_DEPTHSTENCIL */, 0x5a544e49u /* 'INTZ' */,
                      0u /* D3DPOOL_DEFAULT */, out, 0u};
    uint32_t vt = rds32(device), cf = vt ? rds32(vt + 0x5cu) : 0;  // IDirect3DDevice9::CreateTexture
    uint32_t hr = cf ? fx->call(cf, 9, ca) : 0x80004005u;
    uint32_t d3dtex = (int32_t)hr < 0 ? 0 : rds32(out);
    gfree(out);
    if (!d3dtex) return 0;
    uint32_t tex = fme_dr_new_texture();
    if (!tex) return 0;
    uint32_t data = fme_dr_new_texture_data(tex, d3dtex);
    if (!data) return 0;
    wrs32(tex + 0x24u, data);
    // The cache owns a NiTexture reference independent of the temporary
    // ImageSpaceTexture bindings that are released at the end of each pass.
    fx->call_this(0x40f6e0u, tex, 0, NULL);
    fme_dr_intz = tex;
    return tex;
}

uint32_t fme_dr_get_depth_texture(void) {
    fme_early_render_config_init();
    if (!fme_depth_resolve) return 0;
    return fme_dr_get_intz(0, 0);
}

static void fme_dr_resolve_depth(void) {
    uint32_t tex = fme_dr_get_intz(0, 0);
    if (!tex) return;
    uint32_t renderer = rds32(0x11c73b4u);
    uint32_t device = renderer ? rds32(renderer + 0x288u) : 0;
    if (!device) return;
    uint32_t data = rds32(tex + 0x24u);
    uint32_t dvt = data ? rds32(data) : 0;
    uint32_t gf = dvt ? rds32(dvt + 0x9cu) : 0;   // NiDX9TextureData::GetD3DTexture
    uint32_t d3dtex = gf ? fx->call_this(gf, data, 0, NULL) : 0;
    if (!d3dtex) return;
    uint32_t vt = rds32(device);
    if (!vt) return;
    uint32_t settex = rds32(vt + 0x104u), draw = rds32(vt + 0x14cu);
    uint32_t getstate = rds32(vt + 0xe8u), setstate = rds32(vt + 0xe4u);
    if (!settex || !draw || !getstate || !setstate) return;
    // Acquire scratch space and read state before touching the pipeline. An
    // allocation failure must not leave color or depth writes disabled.
    if (!fme_dr_scratch) fme_dr_scratch = gcalloc(1, 16);
    if (!fme_dr_scratch) return;
    uint32_t state[] = {device, 0x9au, fme_dr_scratch + 12}; // POINTSIZE
    if ((int32_t)fx->call(getstate, 3, state) < 0) return;
    uint32_t orig = rds32(state[2]);
    if ((int32_t)fx->call(settex, 3, (uint32_t[]){device, 0, d3dtex}) < 0) return;
    uint32_t off[] = {0, 0};
    fx->call(0xb97de0u, 2, off); // SetZEnable
    fx->call(0xb97e30u, 2, off); // SetZWriteEnable
    fx->call(0xb98380u, 2, off); // SetColorWriteEnable
    uint32_t hr = fx->call(draw, 5, (uint32_t[]){device, 1, 1, fme_dr_scratch, 12});
    fx->call(0x4eced0u, 1, off); // RestoreColorWriteEnable
    fx->call(0x714a60u, 1, off); // RestoreZWriteEnable
    fx->call(0x714a40u, 1, off); // RestoreZEnable
    if ((int32_t)hr < 0) return;
    state[2] = 0x7fa05000u; // RESZ
    fx->call(setstate, 3, state);
    state[2] = orig;
    fx->call(setstate, 3, state);
}

void fme_dr_render_dof(uint32_t thisp) {
    (void)thisp;
    fx->call(0xb6b790u, 0, NULL);   // BSRenderedTexture::StopOffscreen
}

void fme_dr_clear_depth(uint32_t effect) {
    if (!ptr_ok(effect) || !fme_dr_intz) return;
    uint32_t textures = rds32(effect + 0x2c);
    uint32_t slot = ptr_ok(textures) ? rds32(textures + 4 * 4) : 0;
    // Only detach our persistent texture. Vanilla handles borrowed RTs.
    if (!ptr_ok(slot) || rds32(slot + 4) != fme_dr_intz) return;
    fx->call_this(0x66b0d0u, slot + 4, 1, (uint32_t[]){0}); // NiPointer::operator=
    wrs8(slot + 1, 0);
    wrs32(slot + 8, 0);  // nearest
    wrs32(slot + 12, 0); // clamp S and T
}

// ImageSpaceEffectDepthOfField::UpdateParams detour: run the original, then write DepthParams c2.
// 0xB8A790 is ImageSpaceShaderParam::SetPixelConstants(index, a, b, c, d) (thiscall, ret 0x14).
// The Depth Resolve reference requires LOD Flicker Fix (which makes the engine's depth reverse-Z),
// and its formula viewZ = w / (d*z + y) with (near, far-near) is the reverse-Z linearisation. Under
// the standard forward-Z projection (LODFlickerFix=0) the same formula needs (far, near-far).
void fme_depth_params(float nearf, float farf, int reversed, float out[4]) {
    out[0] = -100000000.0f;
    out[1] = reversed ? nearf : farf;
    out[2] = reversed ? farf - nearf : nearf - farf;
    out[3] = nearf * farf;
}
uint32_t fme_dr_update_params(uint32_t thisp, uint32_t a2) {
    fme_dr_in_update = 1;
    uint32_t av = a2;
    uint32_t r = fx->call_this(0xbd66c0u, thisp, 1, &av);
    fme_dr_in_update = 0;
    uint32_t arr = rds32(thisp + 0x1cu);
    uint32_t param = arr ? rds32(arr + 8u) : 0;
    uint32_t sg = rds32(0x11deb7cu);
    uint32_t cam = sg ? rds32(sg + 0xacu) : 0;
    if (param && cam) {
        float nearf = rdsf(cam + 0xecu), farf = rdsf(cam + 0xf0u);
        float f[4];
        fme_depth_params(nearf, farf, fme_lod_flicker_fix, f);
        uint32_t a6[5];
        a6[0] = 2;
        memcpy(&a6[1], f, 16);
        fx->call_this(0xb8a790u, param, 5, a6);
        if (fme_dr_trace_enabled()) {
            static unsigned samples;
            if (samples++ < 8)
                fx->log("depth: ISDOF rev=%d near=%.4f far=%.4f c2=%.4f,%.4f,%.4f,%.4f",
                        fme_lod_flicker_fix, nearf, farf, f[0], f[1], f[2], f[3]);
        }
    }
    return r;
}

// PreResolveDepth skips both of its alternative alpha draws. Submit that
// group once after the first snapshot, before vanilla copies the refraction
// texture. Vanilla retains its water batches, release and second alpha group.
void fme_dr_accum_entry(uint32_t acc) {
    if (!ptr_ok(acc)) return;
    if (rds8(acc + 0x38) && rds32(0x11f9438)) fme_dr_resolve_depth();
    uint32_t alpha = !rds8(acc + 0x167);
    if (fme_dr_trace_enabled() && rds8(acc + 0x38) && rds32(0x11f9438)) {
        static int last = -1;
        static unsigned transitions;
        if (last != (int)alpha && transitions < 64) {
            last = (int)alpha;
            transitions++;
            fx->log("depth: underwater=%u first_alpha=%u rev=%d intz=%d",
                    !alpha, alpha, fme_lod_flicker_fix, fme_dr_intz != 0);
        }
    }
    fx->call_this(0xb650c0u, acc, 1, &alpha);
}

void fme_dr_accum_post(uint32_t acc) {
    if (ptr_ok(acc) && rds8(acc + 0x38) && rds32(0x11f9438)) fme_dr_resolve_depth();
}

// ---- Phase 5A: native Vanilla Plus Terrain (1.0.1) ---------------------------------------------
// Port of the terrain part of Vanilla Plus Terrain 1.0.1: adds the land shader constants to
// ShadowLightShader's pixel constant map, fills LandSpec/LandHeight/LandLODSpec per pass, turns
// on EyePosition in the vertex-constant flags for the landscape passes, generates the 24-pointlight
// landscape passes, and replaces ShadowLightShader::UpdateLights on landscape passes.
int fme_vpt_guard;
static uint32_t fme_vpt_landspec, fme_vpt_landheight, fme_vpt_lodspeccell;
static uint32_t fme_vpt_plcolors, fme_vpt_plpositions, fme_vpt_plcount;
static uint32_t fme_vpt_e_landspec, fme_vpt_e_landheight, fme_vpt_e_fogparams, fme_vpt_e_fogcolor;
static uint32_t fme_vpt_e_lodspec, fme_vpt_e_plcolors, fme_vpt_e_plpositions, fme_vpt_e_plcount;
static uint32_t fme_vpt_cambound, fme_vpt_lightbound, fme_vpt_lightiter;
static unsigned fme_vpt_trace_lines, fme_vpt_max_pointlights, fme_vpt_max_lights;
static int fme_vpt_trace_state = -1;

#define FME_VPT_MAX_POINTLIGHTS 24u
#define FME_VPT_TRACE_LIMIT 256u
static uint64_t fme_vpt_trace_hist[FME_VPT_TRACE_LIMIT];
static unsigned fme_vpt_trace_hist_n;

static int fme_vpt_addr_ok(uint32_t p, uint32_t n) {
    return p > 0x10000u && p < 0xff000000u && n <= 0xff000000u - p;
}
static float fme_vpt_finite_or(float v, float fallback) {
    return isfinite(v) ? v : fallback;
}
static int fme_vpt_entry_ok(uint32_t e) {
    return fme_vpt_addr_ok(e, 0x24u);
}
static void fme_vpt_entry_set(uint32_t e, int enabled, uint32_t regs) {
    if (!fme_vpt_entry_ok(e)) return;
    wrs8(e + 8u, enabled ? 1 : 0);
    wrs32(e + 0x20u, regs);
}
static int fme_vpt_trace_on(void) {
    if (fme_vpt_trace_state < 0) {
        const char *v = getenv("FME_VPT_TRACE");
        fme_vpt_trace_state = v && *v && strcmp(v, "0") != 0;
    }
    return fme_vpt_trace_state;
}
static uint64_t fme_vpt_sig_mix(uint64_t sig, uint32_t v) {
    return (sig ^ v) * 1099511628211ULL;
}
static void fme_vpt_trace_event(uint64_t sig, const char *fmt, ...) {
    if (!fme_vpt_trace_on() || fme_vpt_trace_lines >= FME_VPT_TRACE_LIMIT) return;
    for (unsigned i = 0; i < fme_vpt_trace_hist_n; i++)
        if (fme_vpt_trace_hist[i] == sig) return;
    if (fme_vpt_trace_hist_n >= FME_VPT_TRACE_LIMIT) return;
    fme_vpt_trace_hist[fme_vpt_trace_hist_n++] = sig;
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fme_vpt_trace_lines++;
    if (fx && fx->log) fx->log("vpt: %s", b);
    else fprintf(stderr, "[fme] vpt: %s\n", b);
}
static uint32_t fme_vpt_scratch(uint32_t *pp, uint32_t n) {
    if (!*pp) *pp = gcalloc(1, n);
    return fme_vpt_addr_ok(*pp, n) ? *pp : 0;
}
static void fme_vpt_write4(uint32_t p, const float v[4]) {
    if (!fme_vpt_addr_ok(p, 16u)) return;
    for (uint32_t i = 0; i < 4; i++) wrf(p + 4u * i, v[i]);
}
// Clear the mod's point-light buffers/entries (0 lights, non-landscape passes, reinit). The count
// constant stays enabled at zero, matching the initial terrain-shader state; colour/position arrays
// are disabled and their register counts reset so a later pass cannot see the previous light set.
static void fme_vpt_reset_pointlights(int disable_entries) {
    if (fme_vpt_addr_ok(fme_vpt_plcount, 4u)) wrf(fme_vpt_plcount, 0.0f);
    if (fme_vpt_addr_ok(fme_vpt_plcolors, FME_VPT_MAX_POINTLIGHTS * 16u)) {
        for (uint32_t i = 0; i < FME_VPT_MAX_POINTLIGHTS * 16u; i += 4u) wrf(fme_vpt_plcolors + i, 0.0f);
    }
    if (fme_vpt_addr_ok(fme_vpt_plpositions, FME_VPT_MAX_POINTLIGHTS * 16u)) {
        for (uint32_t i = 0; i < FME_VPT_MAX_POINTLIGHTS * 16u; i += 4u) wrf(fme_vpt_plpositions + i, 0.0f);
    }
    if (disable_entries) {
        fme_vpt_entry_set(fme_vpt_e_plcolors, 0, 0);
        fme_vpt_entry_set(fme_vpt_e_plpositions, 0, 0);
    }
    fme_vpt_entry_set(fme_vpt_e_plcount, 1, 1);
}

static int fme_vpt_isalpha(uint32_t tex) {
    uint32_t rd = rds32(tex + 0x24u);
    uint32_t fmt = rd ? rds32(rd + 0x18u) : 0;
    return fmt == 5u || fmt == 6u || fmt == 1u;   // DXT3, DXT5, RGBA
}

static void fme_vpt_enable_eyepos(void) {
    uint32_t p = 0x11fcc80u;   // ShadowLightShader::spVertexConstantFlags (uint32_t[?])
    wrs32(p + 254u * 4u, rds32(p + 254u * 4u) | (1u << 10));
    for (uint32_t i = 503; i < 561; i++) wrs32(p + i * 4u, rds32(p + i * 4u) | (1u << 10));
}

static void fme_vpt_add_entry(uint32_t map, const char *key, uint32_t flags, uint32_t reg,
                              uint32_t count, uint32_t dsize, uint32_t stride, uint32_t data) {
    uint32_t ks = gstrdup(key), vs = gstrdup("");
    uint32_t a[10] = {ks, flags, 0, reg, count, vs, dsize, stride, data, 0};
    fx->call_this(0xe81d70u, map, 10, a);
    gfree(ks); gfree(vs);
}
static uint32_t fme_vpt_get_entry(uint32_t map, const char *key) {
    uint32_t ks = gstrdup(key);
    uint32_t e = fx->call_this(0xe82640u, map, 1, &ks);
    gfree(ks);
    return e;
}

static void fme_vpt_alloc_buffers(void) {
    if (!fme_vpt_landspec) fme_vpt_landspec = gcalloc(1, 32);
    if (!fme_vpt_landheight) fme_vpt_landheight = gcalloc(1, 32);
    if (!fme_vpt_lodspeccell) fme_vpt_lodspeccell = gcalloc(1, 4);
    if (!fme_vpt_plcolors) fme_vpt_plcolors = gcalloc(1, FME_VPT_MAX_POINTLIGHTS * 16u);
    if (!fme_vpt_plpositions) fme_vpt_plpositions = gcalloc(1, FME_VPT_MAX_POINTLIGHTS * 16u);
    if (!fme_vpt_plcount) fme_vpt_plcount = gcalloc(1, 4);
    if (!fme_vpt_cambound) fme_vpt_cambound = gcalloc(1, 16);
    if (!fme_vpt_lightbound) fme_vpt_lightbound = gcalloc(1, 16);
    if (!fme_vpt_lightiter) fme_vpt_lightiter = gcalloc(1, 4);
}

// ShadowLightShader::InitShaderConstants (0xB7E430, vtable 0x10AF414). Run the original first, then
// append the eight custom constant-map entries the mod installs. StandardFogParams/Color point at
// the engine's FogProperties (0x11FA280 / +0x10).
void fme_vpt_init_constants(uint32_t thisp) {
    fme_vpt_guard = 1;
    fx->call_this(0xb7e430u, thisp, 0, NULL);
    fme_vpt_guard = 0;
    if (!ptr_ok(thisp)) return;
    uint32_t map = rds32(thisp + 0x30u);
    if (!map) return;
    fme_vpt_alloc_buffers();
    fme_vpt_add_entry(map, "LandSpec", 0x10000004u, 32, 2, 4, 4, fme_vpt_landspec);
    fme_vpt_add_entry(map, "LandHeight", 0x10000004u, 34, 2, 4, 4, fme_vpt_landheight);
    fme_vpt_add_entry(map, "StandardFogParams", 0x10000004u, 36, 1, 4, 4, 0x11fa280u);
    fme_vpt_add_entry(map, "StandardFogColor", 0x10000004u, 37, 1, 4, 4, 0x11fa290u);
    fme_vpt_add_entry(map, "LandLODSpec", 0x10000004u, 38, 1, 4, 4, fme_vpt_lodspeccell);
    fme_vpt_add_entry(map, "PointlightColors", 0x10000007u, 39, 24, 16, 4, fme_vpt_plcolors);
    fme_vpt_add_entry(map, "PointlightPositions", 0x10000007u, 63, 24, 16, 4, fme_vpt_plpositions);
    fme_vpt_add_entry(map, "PointlightCount", 0x10000004u, 88, 1, 4, 4, fme_vpt_plcount);
    fme_vpt_e_landspec = fme_vpt_get_entry(map, "LandSpec");
    fme_vpt_e_landheight = fme_vpt_get_entry(map, "LandHeight");
    fme_vpt_e_fogparams = fme_vpt_get_entry(map, "StandardFogParams");
    fme_vpt_e_fogcolor = fme_vpt_get_entry(map, "StandardFogColor");
    fme_vpt_e_lodspec = fme_vpt_get_entry(map, "LandLODSpec");
    fme_vpt_e_plcolors = fme_vpt_get_entry(map, "PointlightColors");
    fme_vpt_e_plpositions = fme_vpt_get_entry(map, "PointlightPositions");
    fme_vpt_e_plcount = fme_vpt_get_entry(map, "PointlightCount");
    // Start from the single-sun state: PointlightCount stays enabled at zero, colour/position
    // arrays disabled with zero register counts until a landscape pass uploads point lights.
    fme_vpt_reset_pointlights(1);
}

// BSShaderPPLightingProperty::SetLandscapeSpecularExponents (0xB66640, ret 0x28). The engine lets
// the mod capture the ten exponents; the per-texture values are then read in UpdateToggles.
void fme_vpt_set_specular(uint32_t thisp, uint32_t sp) {
    uint32_t ex = rds32(thisp + 0xc4u);
    uint32_t n = rds16(thisp + 0xa8u);
    if (!ex || n > 10) n = n > 10 ? 10 : n;
    for (uint32_t i = 0; i < n; i++) wrs8(ex + i, (uint8_t)(rds32(sp + 4u + 4u * i) & 0xff));
}

// ShadowLightShader::UpdateToggles (0xB795B0, ret 0x18). Call the original, then enable the mod's
// constants for the relevant terrain pass and fill their source buffers.
uint32_t fme_vpt_update_toggles(uint32_t thisp, uint32_t sp) {
    uint32_t a[6];
    for (int i = 0; i < 6; i++) a[i] = rds32(sp + 4u + 4u * (uint32_t)i);
    fme_vpt_guard = 1;
    uint32_t r = fx->call_this(0xb795b0u, thisp, 6, a);
    fme_vpt_guard = 0;
    uint32_t rpt = a[0], prop = a[2], pass = a[4];
    if (fme_vpt_e_landspec) wrs8(fme_vpt_e_landspec + 8u, 0);
    if (fme_vpt_e_landheight) wrs8(fme_vpt_e_landheight + 8u, 0);
    if (fme_vpt_e_fogparams) wrs8(fme_vpt_e_fogparams + 8u, 0);
    if (fme_vpt_e_fogcolor) wrs8(fme_vpt_e_fogcolor + 8u, 0);
    if (fme_vpt_e_lodspec) wrs8(fme_vpt_e_lodspec + 8u, 0);
    if (rpt == 254u) {
        int use = 0;
        uint32_t arr = rds32(prop + 0xb0u);   // ppTextures[1]
        uint32_t n = rds16(prop + 0xa8u);
        for (uint32_t i = 0; arr && i < n; i++) {
            uint32_t t = rds32(arr + 4u * i);
            if (t) use |= fme_vpt_isalpha(t);
        }
        wrf(fme_vpt_lodspeccell, use ? 30.0f : 0.0f);
        if (fme_vpt_e_lodspec) wrs8(fme_vpt_e_lodspec + 8u, 1);
    } else if (rpt >= 503u && rpt <= 558u) {
        uint32_t st = rds32(prop + 0xccu), ex = rds32(prop + 0xc4u);
        uint32_t arr0 = rds32(prop + 0xacu);   // ppTextures[0]
        for (uint32_t i = 0; i < 8; i++) {
            int h = (st ? rds8(st + i) : 0) * (ex ? rds8(ex + i) : 0);
            wrf(fme_vpt_landspec + 4u * i, (float)h);
            uint32_t t = arr0 ? rds32(arr0 + 4u * i) : 0;
            wrf(fme_vpt_landheight + 4u * i, t ? (float)fme_vpt_isalpha(t) : 0.0f);
        }
        if (fme_vpt_e_landspec) wrs8(fme_vpt_e_landspec + 8u, 1);
        if (fme_vpt_e_landheight) wrs8(fme_vpt_e_landheight + 8u, 1);
        if (fme_vpt_e_fogparams) wrs8(fme_vpt_e_fogparams + 8u, 1);
        if (fme_vpt_e_fogcolor) wrs8(fme_vpt_e_fogcolor + 8u, 1);
    } else if (rpt == 560u) {
        uint32_t idx = rds8(pass + 0xbu);   // RenderPass::cCurrLandTexture
        uint32_t arr = rds32(prop + 0xb0u);   // ppTextures[1]
        uint32_t n = rds16(prop + 0xa8u);
        uint32_t t = (arr && idx < n) ? rds32(arr + 4u * idx) : 0;
        wrf(fme_vpt_lodspeccell, t ? (float)fme_vpt_isalpha(t) * 30.0f : 0.0f);
        if (fme_vpt_e_lodspec) wrs8(fme_vpt_e_lodspec + 8u, 1);
    }
    return r;
}

// ShadowLightShader::LoadStagesAndPasses (0xB7A730) and Reinitialize (0xB78980): run the engine's
// method and turn on EyePosition in the landscape vertex-constant flags afterwards.
uint32_t fme_vpt_load_stages(uint32_t thisp) {
    fme_vpt_guard = 1;
    uint32_t r = fx->call_this(0xb7a730u, thisp, 0, NULL);
    fme_vpt_guard = 0;
    fme_vpt_enable_eyepos();
    return r;
}
void fme_vpt_reinitialize(uint32_t thisp) {
    fme_vpt_guard = 1;
    fx->call_this(0xb78980u, thisp, 0, NULL);
    fme_vpt_guard = 0;
    fme_vpt_enable_eyepos();
    fme_vpt_reset_pointlights(1);
    if (fme_vpt_addr_ok(fme_vpt_cambound, 16u)) {
        for (uint32_t i = 0; i < 3; i++) wrf(fme_vpt_cambound + 4u * i, 0.0f);
        wrf(fme_vpt_cambound + 12u, 70.0f);
    }
}

// ---- Phase 5A: Vanilla Plus Terrain pass generation and lighting --------------------------------
// BSShaderPPLightingProperty::AddPasses (0xBDF790, ret 0x18). Capture the camera-bound sphere the
// reference stores in BSShaderPPLightingProperty::kCameraBound before AddPass_Landscape sorts
// lights toward it. Every AddPasses vtable entry points here.
void fme_vpt_add_passes_capture(uint32_t thisp, uint32_t sp) {
    (void)thisp;
    if (!fme_vpt_addr_ok(sp, 0x1cu)) return;
    uint32_t base = fme_vpt_scratch(&fme_vpt_cambound, 16u);
    if (!base) return;
    uint32_t acc = rds32(sp + 0x14u);   // BSShaderAccumulator*
    uint32_t cam = fme_vpt_addr_ok(acc, 0xcu) ? rds32(acc + 8u) : 0;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (fme_vpt_addr_ok(cam, 0x98u)) {   // NiCamera::m_kWorld.m_Translate (+0x8c)
        x = fme_vpt_finite_or(rdsf(cam + 0x8cu), 0.0f);
        y = fme_vpt_finite_or(rdsf(cam + 0x90u), 0.0f);
        z = fme_vpt_finite_or(rdsf(cam + 0x94u), 0.0f);
    }
    wrf(base, x);
    wrf(base + 4u, y);
    wrf(base + 8u, z);
    wrf(base + 12u, 70.0f);
}

static uint32_t fme_vpt_geometry_shape(uint32_t geom) {
    if (!fme_vpt_addr_ok(geom, 0x1cu)) return 0;
    uint32_t parent = rds32(geom + 0x18u);
    if (!fme_vpt_addr_ok(parent, 4u)) return 0;
    uint32_t vt = rds32(parent);
    if (!fme_vpt_addr_ok(vt, 0x18u)) return 0;
    uint32_t fn = rds32(vt + 0x14u);   // NiObject::IsMultiBoundNode in the game's vtable
    if (!fx || !fx->call_this || !fme_vpt_addr_ok(fn, 1u)) return 0;
    uint32_t mbnode = fx->call_this(fn, parent, 0, NULL);
    if (!fme_vpt_addr_ok(mbnode, 0xb0u)) return 0;
    uint32_t mb = rds32(mbnode + 0xacu);
    if (!fme_vpt_addr_ok(mb, 0x10u)) return 0;
    uint32_t shape = rds32(mb + 0xcu);
    return ptr_ok(shape) ? shape : 0;
}

static int fme_vpt_light_is_lit(uint32_t light) {
    if (!fme_vpt_addr_ok(light, 0xe0u)) return 0;
    float dim = rdsf(light + 0xc4u);
    float r = rdsf(light + 0xd4u), g = rdsf(light + 0xd8u), b = rdsf(light + 0xdcu);
    if (!isfinite(dim) || !isfinite(r) || !isfinite(g) || !isfinite(b)) return 0;
    const float minv = 1.0f / 255.0f;
    return r * dim > minv || g * dim > minv || b * dim > minv;
}

static int fme_vpt_light_in_bound(uint32_t light, uint32_t shape, uint32_t scratch) {
    if (!shape) return 1;
    if (!fme_vpt_addr_ok(light, 0xe4u) || !fme_vpt_addr_ok(scratch, 16u)) return 0;
    float x = rdsf(light + 0x8cu), y = rdsf(light + 0x90u), z = rdsf(light + 0x94u);
    float radius = rdsf(light + 0xe0u);
    if (!isfinite(x) || !isfinite(y) || !isfinite(z) || !isfinite(radius) || radius < 0.0f) return 0;
    wrf(scratch, x);
    wrf(scratch + 4u, y);
    wrf(scratch + 8u, z);
    wrf(scratch + 12u, radius);
    uint32_t arg = scratch;
    if (!fx || !fx->call_this) return 0;
    return fx->call_this(0xc382b0u, shape, 1, &arg) != 0;
}

static uint32_t fme_vpt_last_pass(uint32_t arr) {
    if (!fme_vpt_addr_ok(arr, 0x14u)) return 0;
    uint32_t base = rds32(arr + 4u);   // RenderPassArray::m_pBase
    uint32_t count = rds32(arr + 0x10u);   // RenderPassArray::uiPassCount
    if (!count) return 0;
    uint64_t bytes = (uint64_t)count * 4u;
    if (bytes > 0xff000000u || !fme_vpt_addr_ok(base, (uint32_t)bytes)) return 0;
    return rds32(base + 4u * (count - 1u));
}

// BSShaderPPLightingProperty::AddPass_Landscape (0xBDF3E0, ret 0x1c). Builds the terrain pass
// with up to 24 lit, in-bound active non-shadow point lights and the LOD blend pass 560.
// Returns 1 when handled (hook skips the original); 0 leaves the original path untouched.
int fme_vpt_add_pass_landscape(uint32_t thisp, uint32_t sp) {
    if (!fme_vpt_addr_ok(sp, 0x20u) || !fme_vpt_addr_ok(thisp, 0xccu)) return 0;
    uint32_t geom = rds32(sp + 4u);
    uint32_t sun = rds32(sp + 8u);
    uint32_t pass_count_p = rds32(sp + 0xcu);
    int add_pass = rds8(sp + 0x10u) != 0;
    uint32_t enable_p = rds32(sp + 0x14u);
    int canopy = rds8(sp + 0x1cu) != 0;
    if (!fme_vpt_addr_ok(geom, 0x1cu) || !fme_vpt_addr_ok(pass_count_p, 2u)) return 0;
    uint32_t arr = rds32(thisp + 0x3cu);   // BSShaderProperty::pRenderPassArray
    if (add_pass && !fme_vpt_addr_ok(arr, 0x14u)) return 0;
    if (!fx || !fx->call_this || (add_pass && !fx->call)) return 0;
    uint32_t cambound = fme_vpt_scratch(&fme_vpt_cambound, 16u);
    uint32_t lightbound = fme_vpt_scratch(&fme_vpt_lightbound, 16u);
    uint32_t lightiter = fme_vpt_scratch(&fme_vpt_lightiter, 4u);
    if (!cambound || !lightbound || !lightiter) return 0;

    uint32_t cambound_arg = cambound;
    fx->call_this(0xb70390u, thisp, 1, &cambound_arg);   // ResortLights(&kCameraBound)
    uint32_t shape = fme_vpt_geometry_shape(geom);

    uint32_t points[FME_VPT_MAX_POINTLIGHTS] = {0};
    uint32_t used = 0, eligible = 0, guard = 0;
    wrs32(lightiter, 0);
    uint32_t light = fx->call_this(0xb70600u, thisp, 1, &lightiter);
    while (light && used < FME_VPT_MAX_POINTLIGHTS && guard++ < 1024u) {
        if (fme_vpt_addr_ok(light, 0xfcu)) {
            uint32_t pLight = rds32(light + 0xf8u);
            if (pLight && fme_vpt_light_is_lit(pLight) &&
                fme_vpt_light_in_bound(pLight, shape, lightbound)) {
                eligible++;
                points[used++] = light;
            }
        }
        if (used >= FME_VPT_MAX_POINTLIGHTS) break;
        light = fx->call_this(0xb70700u, thisp, 1, &lightiter);
    }

    uint32_t usLandPassCount = rds16(thisp + 0xc8u);
    // The engine's landscape texture loaders accept at most 7 diffuse layers
    // (index 0 plus a 1..6 loop), so a landscape property carries a count of 0..6.
    // Reference clamped to 7, which emits 561..566 for a 7-layer property; those
    // numbers belong to unrelated engine passes. Keep the generated pass in the
    // valid landscape range 503..558 (560 is the separate LOD blend pass).
    uint32_t pass_count = usLandPassCount >= 6u ? 6u : usLandPassCount;
    uint32_t flags1 = rds32(thisp + 0x24u);
    uint32_t pass_num;
    uint32_t uploaded = 0;
    int lod_added = 0;
    if (used) {
        pass_num = 8u * pass_count + 505u + (canopy ? 1u : 0u);
        if (used > 6u) pass_num += 2u;
        if (used > 12u) pass_num += 2u;
        if (add_pass) {
            uint32_t aa[8] = {geom, pass_num, 1u, 0u, 0u, 0u, 0u, 0u};
            fx->call_this(0xba9ee0u, arr, 8, aa);
            uint32_t pPass = fme_vpt_last_pass(arr);
            if (fme_vpt_addr_ok(pPass, 0x10u) && fx->call) {
                uint32_t sl[27] = {0};
                sl[0] = pPass;
                sl[1] = (uint8_t)(1u + used);
                sl[2] = sun;
                for (uint32_t i = 0; i < FME_VPT_MAX_POINTLIGHTS; i++) sl[3u + i] = points[i];
                fx->call(0xba8c50u, 27, sl);   // RenderPass::SetLights
                uploaded = 1u + used;
            }
        } else {
            wrs16(pass_count_p, (uint16_t)(rds16(pass_count_p) + 1u));
        }
    } else {
        pass_num = 8u * pass_count + 503u + (canopy ? 1u : 0u);
        if (add_pass) {
            uint32_t aa[8] = {geom, pass_num, 1u, 1u, sun, 0u, 0u, 0u};
            fx->call_this(0xba9ee0u, arr, 8, aa);
            uploaded = 1u;
        } else {
            wrs16(pass_count_p, (uint16_t)(rds16(pass_count_p) + 1u));
        }
    }
    if (fme_vpt_addr_ok(enable_p, 1u)) wrs8(enable_p, 0);
    if (add_pass && rds8(0x11f94abu) && !(flags1 & 0x4000u)) {
        uint32_t aa[8] = {geom, 560u, 0u, 1u, sun, 0u, 0u, 0u};
        fx->call_this(0xba9ee0u, arr, 8, aa);
        uint32_t pPass = fme_vpt_last_pass(arr);
        if (fme_vpt_addr_ok(pPass, 0xcu)) wrs8(pPass + 0xbu, 9);
        lod_added = 1;
    } else {
        wrs16(pass_count_p, (uint16_t)(rds16(pass_count_p) + 1u));
    }
    if (fme_vpt_trace_on()) {
        uint64_t sig = 1469598103934665603ULL;
        sig = fme_vpt_sig_mix(sig, 1u);
        sig = fme_vpt_sig_mix(sig, pass_num);
        sig = fme_vpt_sig_mix(sig, eligible);
        sig = fme_vpt_sig_mix(sig, used);
        sig = fme_vpt_sig_mix(sig, uploaded);
        sig = fme_vpt_sig_mix(sig, canopy ? 1u : 0u);
        sig = fme_vpt_sig_mix(sig, add_pass ? 1u : 0u);
        sig = fme_vpt_sig_mix(sig, lod_added ? 1u : 0u);
        fme_vpt_trace_event(sig,
                            "addpass pass=%u eligible=%u selected=%u uploaded=%u points=%u canopy=%u add=%u lod=%u",
                            pass_num, eligible, used, uploaded, used, canopy ? 1u : 0u,
                            add_pass ? 1u : 0u, lod_added);
    }
    return 1;
}

// ShadowLightShader::UpdateLights call site (0xB7DBAC -> 0xB78A90). Landscape pass types
// 503..558 get the native 24-pointlight implementation; all other passes fall back to the
// original call after clearing the mod's stale pointlight state (LOD pass 560, etc).
int fme_vpt_update_lights_call(uint32_t thisp, uint32_t sp) {
    (void)thisp;
    if (!fme_vpt_addr_ok(sp, 0x54u)) return 0;
    uint32_t pass_type = rds32(sp + 0x4cu);
    if (pass_type < 503u || pass_type > 558u) {
        fme_vpt_reset_pointlights(1);
        if (fme_vpt_trace_on()) {
            uint64_t sig = 1469598103934665603ULL;
            sig = fme_vpt_sig_mix(sig, 2u);
            sig = fme_vpt_sig_mix(sig, pass_type);
            fme_vpt_trace_event(sig, "update path=original pass=%u points=0", pass_type);
        }
        return 0;
    }
    uint32_t prop = rds32(sp);
    uint32_t pass = rds32(sp + 4u);
    uint32_t transform = rds32(sp + 0x48u);
    if (!fme_vpt_addr_ok(prop, 0x70u) || !fme_vpt_addr_ok(pass, 0x10u) ||
        !fme_vpt_addr_ok(transform, 0x34u)) {
        return 0;
    }

    float m[16];
    for (uint32_t i = 0; i < 16; i++) m[i] = rdsf(sp + 8u + 4u * i);
    uint32_t num_lights = rds8(pass + 9u);
    uint32_t scenes = rds32(pass + 0xcu);
    if (num_lights && !fme_vpt_addr_ok(scenes, num_lights * 4u)) {
        num_lights = 0;
        scenes = 0;
    }
    uint32_t scene_node = rds32(0x11f91c8u);
    float off_x = 0.0f, off_y = 0.0f, off_z = 0.0f;
    if (fme_vpt_addr_ok(scene_node, 0x1f0u)) {
        off_x = fme_vpt_finite_or(rdsf(scene_node + 0x1e4u), 0.0f);
        off_y = fme_vpt_finite_or(rdsf(scene_node + 0x1e8u), 0.0f);
        off_z = fme_vpt_finite_or(rdsf(scene_node + 0x1ecu), 0.0f);
    }
    int hdr = rds8(0x11f941eu) != 0;
    int interior = rds8(0x11f9427u) != 0;
    float forced = fme_vpt_finite_or(rdsf(prop + 0x6cu), 1.0f);
    float sun_dim = fme_vpt_finite_or(rdsf(0x11f9190u), 1.0f);
    float magic = fme_vpt_finite_or(rdsf(0x11f947cu), 0.0f);
    float scale = rdsf(transform + 0x30u);
    int can_points = fme_vpt_addr_ok(fme_vpt_plcolors, FME_VPT_MAX_POINTLIGHTS * 16u) &&
                     fme_vpt_addr_ok(fme_vpt_plpositions, FME_VPT_MAX_POINTLIGHTS * 16u) &&
                     fme_vpt_addr_ok(fme_vpt_plcount, 4u);

    float pcol[FME_VPT_MAX_POINTLIGHTS][4];
    float ppos[FME_VPT_MAX_POINTLIGHTS][4];
    memset(pcol, 0, sizeof pcol);
    memset(ppos, 0, sizeof ppos);
    float sun_pos[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float sun_col[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float sun_amb[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    uint32_t eligible = 0, selected = 0, point_count = 0;
    int sun_found = 0;

    uint32_t idx = 0;
    while (idx < num_lights && point_count < FME_VPT_MAX_POINTLIGHTS) {
        uint32_t scene_light = scenes ? rds32(scenes + 4u * idx) : 0;
        if (!fme_vpt_addr_ok(scene_light, 0xfcu)) {
            idx++;
            continue;
        }
        uint32_t pLight = rds32(scene_light + 0xf8u);
        if (!fme_vpt_addr_ok(pLight, 0xfcu) || rds8(scene_light + 0xf5u)) {
            idx++;
            continue;
        }
        eligible++;
        int is_point = rds8(scene_light + 0xf4u) != 0;
        float fLod = rdsf(scene_light + 0xd0u);
        float fFade = rdsf(scene_light + 0xd4u);
        float dimmer = rdsf(pLight + 0xc4u);
        float diff_r = rdsf(pLight + 0xd4u), diff_g = rdsf(pLight + 0xd8u),
              diff_b = rdsf(pLight + 0xdcu);
        if (!isfinite(fLod) || !isfinite(fFade) || !isfinite(dimmer) ||
            !isfinite(diff_r) || !isfinite(diff_g) || !isfinite(diff_b)) {
            idx++;
            continue;
        }
        if (is_point) {
            if (!can_points) {
                idx++;
                continue;
            }
            float tx = rdsf(pLight + 0x8cu), ty = rdsf(pLight + 0x90u),
                  tz = rdsf(pLight + 0x94u);
            float radius = rdsf(pLight + 0xe0u);
            if (!isfinite(tx) || !isfinite(ty) || !isfinite(tz) || !isfinite(radius) ||
                radius < 0.0f || !isfinite(scale) || !(scale > 0.0f)) {
                idx++;
                continue;
            }
            float px = tx + off_x, py = ty + off_y, pz = tz + off_z;
            if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) {
                idx++;
                continue;
            }
            float rx = px * m[0] + py * m[4] + pz * m[8] + m[12];
            float ry = px * m[1] + py * m[5] + pz * m[9] + m[13];
            float rz = px * m[2] + py * m[6] + pz * m[10] + m[14];
            float rw = px * m[3] + py * m[7] + pz * m[11] + m[15];
            if (!isfinite(rx) || !isfinite(ry) || !isfinite(rz) || !isfinite(rw) || rw == 0.0f) {
                idx++;
                continue;
            }
            rx /= rw;
            ry /= rw;
            rz /= rw;
            float w = radius / scale;
            if (!isfinite(rx) || !isfinite(ry) || !isfinite(rz) || !isfinite(w)) {
                idx++;
                continue;
            }
            float fDim = dimmer;
            if (!hdr && fDim > 1.0f) fDim = 1.0f;
            fDim *= forced;
            fDim *= fLod;
            if (!isfinite(fDim)) {
                idx++;
                continue;
            }
            if (forced < 1.0f) fDim = 0.0f;
            float cr = diff_r * fDim, cg = diff_g * fDim, cb = diff_b * fDim;
            if (!isfinite(cr) || !isfinite(cg) || !isfinite(cb)) {
                idx++;
                continue;
            }
            ppos[point_count][0] = rx;
            ppos[point_count][1] = ry;
            ppos[point_count][2] = rz;
            ppos[point_count][3] = w;
            pcol[point_count][0] = cr;
            pcol[point_count][1] = cg;
            pcol[point_count][2] = cb;
            pcol[point_count][3] = fFade;
            point_count++;
            selected++;
        } else {
            float dx = rdsf(pLight + 0xf0u), dy = rdsf(pLight + 0xf4u),
                  dz = rdsf(pLight + 0xf8u);
            if (!isfinite(dx) || !isfinite(dy) || !isfinite(dz)) {
                idx++;
                continue;
            }
            float len2 = dx * dx + dy * dy + dz * dz;
            if (!isfinite(len2) || len2 <= 0.0f) {
                idx++;
                continue;
            }
            float len = sqrtf(len2);
            if (!isfinite(len) || len <= 1e-20f) {
                idx++;
                continue;
            }
            dx = -dx / len;
            dy = -dy / len;
            dz = -dz / len;
            float tx = dx * m[0] + dy * m[4] + dz * m[8];
            float ty = dx * m[1] + dy * m[5] + dz * m[9];
            float tz = dx * m[2] + dy * m[6] + dz * m[10];
            len2 = tx * tx + ty * ty + tz * tz;
            if (!isfinite(len2) || len2 <= 0.0f) {
                idx++;
                continue;
            }
            len = sqrtf(len2);
            if (!isfinite(len) || len <= 1e-20f) {
                idx++;
                continue;
            }
            dx = tx / len;
            dy = ty / len;
            dz = tz / len;
            float fDim = dimmer;
            if (!hdr && fDim > 1.0f) fDim = 1.0f;
            fDim *= forced;
            fDim *= fLod;
            if (!isfinite(fDim)) {
                idx++;
                continue;
            }
            if (hdr && !interior) {
                fDim *= sun_dim;
                if (!isfinite(fDim)) {
                    idx++;
                    continue;
                }
            }
            float cr = diff_r * fDim, cg = diff_g * fDim, cb = diff_b * fDim;
            if (!isfinite(cr) || !isfinite(cg) || !isfinite(cb)) {
                idx++;
                continue;
            }
            float ar = rdsf(pLight + 0xc8u), ag = rdsf(pLight + 0xccu),
                  ab = rdsf(pLight + 0xd0u);
            if (!isfinite(ar) || !isfinite(ag) || !isfinite(ab)) {
                idx++;
                continue;
            }
            float aDim = dimmer;
            if (!hdr && aDim > 1.0f) aDim = 1.0f;
            ar *= aDim;
            ag *= aDim;
            ab *= aDim;
            if (!isfinite(ar) || !isfinite(ag) || !isfinite(ab)) {
                idx++;
                continue;
            }
            if (magic > 0.0f) {
                double lumD = (double)ar * 0.33 + (double)ag * 0.34 + (double)ab + 0.33;
                float lum = (float)lumD;
                if (!isfinite(lum)) {
                    idx++;
                    continue;
                }
                if (lum > 0.0f) {
                    float mult = 1.0f;
                    if (lum <= magic) mult = magic / lum;
                    if (!isfinite(mult)) {
                        idx++;
                        continue;
                    }
                    ar = (ar + 0.1f) * mult;
                    ag = (ag + 0.1f) * mult;
                    ab = (ab + 0.1f) * mult;
                } else {
                    ar = ag = ab = magic;
                }
                if (!isfinite(ar) || !isfinite(ag) || !isfinite(ab)) {
                    idx++;
                    continue;
                }
            }
            ar *= forced;
            ag *= forced;
            ab *= forced;
            if (!isfinite(ar) || !isfinite(ag) || !isfinite(ab)) {
                idx++;
                continue;
            }
            sun_pos[0] = dx;
            sun_pos[1] = dy;
            sun_pos[2] = dz;
            sun_pos[3] = 1.0f;
            sun_col[0] = cr;
            sun_col[1] = cg;
            sun_col[2] = cb;
            sun_col[3] = fFade;
            sun_amb[0] = ar;
            sun_amb[1] = ag;
            sun_amb[2] = ab;
            sun_amb[3] = 1.0f;
            sun_found = 1;
            selected++;
        }
        idx++;
    }

    if (can_points) {
        wrf(fme_vpt_plcount, (float)point_count);
        for (uint32_t i = 0; i < FME_VPT_MAX_POINTLIGHTS; i++) {
            fme_vpt_write4(fme_vpt_plcolors + 16u * i, pcol[i]);
            fme_vpt_write4(fme_vpt_plpositions + 16u * i, ppos[i]);
        }
    }
    if (sun_found) {
        fme_vpt_write4(0x11fd9a8u, sun_pos);   // ShadowLightShader::GetLightPositions()[0]
        fme_vpt_write4(0x11fa0d0u, sun_col);   // ShadowLightShader::GetLightColors()[0]
        fme_vpt_write4(0x11fa0c0u, sun_amb);   // ShadowLightShader::GetAmbientColor()[0]
    }

    uint32_t e2 = rds32(0x11fec30u + 8u);      // pixel constant map entry 2
    uint32_t e7 = rds32(0x11fec30u + 0x1cu);   // pixel constant map entry 7
    uint32_t pix2 = fme_vpt_entry_ok(e2) ? rds8(e2 + 8u) : 0u;
    uint32_t pix7 = fme_vpt_entry_ok(e7) ? rds8(e7 + 8u) : 0u;
    if (fme_vpt_entry_ok(e2)) wrs32(e2 + 0x20u, sun_found ? 1u : 0u);
    if (fme_vpt_entry_ok(e7)) wrs32(e7 + 0x20u, sun_found ? 1u : 0u);
    if (fme_vpt_entry_ok(e2) && pix2 && fme_vpt_entry_ok(fme_vpt_e_plcolors))
        fme_vpt_entry_set(fme_vpt_e_plcolors, 1, point_count);
    else
        fme_vpt_entry_set(fme_vpt_e_plcolors, 0, 0);
    // The terrain pixel shaders declare PointlightPositions without the engine's standard
    // PSLightPosition (entry 7), so either lighting entry being active means positions are used.
    if ((pix2 || pix7) && fme_vpt_entry_ok(fme_vpt_e_plpositions))
        fme_vpt_entry_set(fme_vpt_e_plpositions, 1, point_count);
    else
        fme_vpt_entry_set(fme_vpt_e_plpositions, 0, 0);
    fme_vpt_entry_set(fme_vpt_e_plcount, 1, 1);

    uint32_t uploaded = point_count + (sun_found ? 1u : 0u);
    if (point_count > fme_vpt_max_pointlights) fme_vpt_max_pointlights = point_count;
    if (uploaded > fme_vpt_max_lights) fme_vpt_max_lights = uploaded;
    if (fme_vpt_trace_on()) {
        uint32_t e2_reg = fme_vpt_entry_ok(e2) ? rds32(e2 + 0x20u) : 0u;
        uint32_t e7_reg = fme_vpt_entry_ok(e7) ? rds32(e7 + 0x20u) : 0u;
        uint32_t c_en = fme_vpt_entry_ok(fme_vpt_e_plcolors) ? rds8(fme_vpt_e_plcolors + 8u) : 0u;
        uint32_t c_reg = fme_vpt_entry_ok(fme_vpt_e_plcolors) ? rds32(fme_vpt_e_plcolors + 0x20u) : 0u;
        uint32_t p_en = fme_vpt_entry_ok(fme_vpt_e_plpositions) ? rds8(fme_vpt_e_plpositions + 8u) : 0u;
        uint32_t p_reg = fme_vpt_entry_ok(fme_vpt_e_plpositions) ? rds32(fme_vpt_e_plpositions + 0x20u) : 0u;
        uint64_t sig = 1469598103934665603ULL;
        sig = fme_vpt_sig_mix(sig, 3u);
        sig = fme_vpt_sig_mix(sig, pass_type);
        sig = fme_vpt_sig_mix(sig, eligible);
        sig = fme_vpt_sig_mix(sig, selected);
        sig = fme_vpt_sig_mix(sig, uploaded);
        sig = fme_vpt_sig_mix(sig, point_count);
        sig = fme_vpt_sig_mix(sig, sun_found ? 1u : 0u);
        sig = fme_vpt_sig_mix(sig, e2_reg);
        sig = fme_vpt_sig_mix(sig, e7_reg);
        sig = fme_vpt_sig_mix(sig, (c_en << 16) | c_reg);
        sig = fme_vpt_sig_mix(sig, (p_en << 16) | p_reg);
        sig = fme_vpt_sig_mix(sig, fme_vpt_max_pointlights);
        sig = fme_vpt_sig_mix(sig, fme_vpt_max_lights);
        fme_vpt_trace_event(sig,
                            "update path=native pass=%u eligible=%u selected=%u uploaded=%u points=%u sun=%u "
                            "regs2=%u regs7=%u colors=%u/%u positions=%u/%u count=%u max_points=%u max_lights=%u",
                            pass_type, eligible, selected, uploaded, point_count, sun_found ? 1u : 0u,
                            e2_reg, e7_reg, c_en, c_reg, p_en, p_reg, point_count,
                            fme_vpt_max_pointlights, fme_vpt_max_lights);
    }
    return 1;
}

// ---- Phase 5A: native Vanilla Plus Particles (1.0.3) -----------------------------------------
// Port of Vanilla Plus Particles: particle vertex declarations gain TEXCOORD1 (size and optional
// texture index), the stream stride/locks follow the larger layout, the three packing routines
// fill the new vertex format, and BSShaderNoLighting loads five soft pixel shader variants that
// sample the resolved scene depth from ImageSpaceManager.
#define FME_VPP_SOFT_COUNT 5u
#define FME_VPP_TRACE_LIMIT 256u
int fme_vpp_guard;
static uint32_t fme_vpp_soft_ps[FME_VPP_SOFT_COUNT];
static uint32_t fme_vpp_decl_elems, fme_vpp_decl_out;
static uint32_t fme_vpp_vsconst_buf, fme_vpp_psconst_buf;
static uint32_t fme_vpp_stage_slot;
static uint32_t fme_vpp_extra_slot;
static uint32_t fme_vpp_name_guest[FME_VPP_SOFT_COUNT];
static _Thread_local int fme_vpp_last_tex_indices;
static unsigned fme_vpp_trace_lines, fme_vpp_trace_hist_n;
static int fme_vpp_trace_state = -1;
static uint64_t fme_vpp_trace_hist[FME_VPP_TRACE_LIMIT];
static const char *const fme_vpp_soft_names[FME_VPP_SOFT_COUNT] = {
    "NOLIGHTTEXSOFT.pso",
    "NOLIGHTVCONLYSOFT.pso",
    "NOLIGHTTEXVCSOFT.pso",
    "NOLIGHTTEXVCPMASOFT.pso",
    "NOLIGHTMATSOFT.pso",
};

static int fme_vpp_ok(uint32_t p, uint32_t n) {
    return p > 0x10000u && p < 0xff000000u && n <= 0xff000000u - p;
}
static float fme_vpp_finite_or(float v, float fallback) {
    return isfinite(v) ? v : fallback;
}
static uint32_t fme_vpp_guest_word(uint32_t *slot, uint32_t n) {
    if (!*slot) *slot = gcalloc(1, n);
    return *slot && *slot < 0xff000000u && n <= 0xff000000u - *slot ? *slot : 0;
}
static int fme_vpp_trace_on(void) {
    if (fme_vpp_trace_state < 0) {
        const char *v = getenv("FME_VPP_TRACE");
        fme_vpp_trace_state = v && *v && strcmp(v, "0") != 0;
    }
    return fme_vpp_trace_state;
}
static uint64_t fme_vpp_sig_mix(uint64_t sig, uint32_t v) {
    return (sig ^ v) * 1099511628211ULL;
}
static void fme_vpp_trace(uint32_t kind, uint32_t a, uint32_t b, const char *fmt, ...) {
    if (!fme_vpp_trace_on() || fme_vpp_trace_lines >= FME_VPP_TRACE_LIMIT) return;
    uint64_t sig = fme_vpp_sig_mix(fme_vpp_sig_mix(1469598103934665603ULL, kind), a);
    sig = fme_vpp_sig_mix(sig, b);
    for (unsigned i = 0; i < fme_vpp_trace_hist_n; i++)
        if (fme_vpp_trace_hist[i] == sig) return;
    if (fme_vpp_trace_hist_n >= FME_VPP_TRACE_LIMIT) return;
    fme_vpp_trace_hist[fme_vpp_trace_hist_n++] = sig;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fme_vpp_trace_lines++;
    if (fx && fx->log) fx->log("vpp: %s", buf);
    else fprintf(stderr, "[fme] vpp: %s\n", buf);
}

// ---- Vertex declarations and stride/lock adjustments -------------------------------
static void fme_vpp_decl_write(uint32_t at, uint16_t stream, uint16_t offset, uint8_t type,
                               uint8_t method, uint8_t usage, uint8_t usage_index) {
    wrs16(at, stream);
    wrs16(at + 2u, offset);
    wrs8(at + 4u, type);
    wrs8(at + 5u, method);
    wrs8(at + 6u, usage);
    wrs8(at + 7u, usage_index);
}
static void fme_vpp_decl_fill(int with_texture_index) {
    const uint32_t base = fme_vpp_decl_elems;
    fme_vpp_decl_write(base + 0u, 0, 0, 2, 0, 0, 0);   // POSITION, FLOAT3
    fme_vpp_decl_write(base + 8u, 0, 12, 2, 0, 3, 0);  // NORMAL, FLOAT3
    // Packed ARGB needs D3DDECLTYPE_D3DCOLOR (normalized BGRA). UBYTE4 (5)
    // would pass 0..255 to the shader and overexpose additive effects.
    fme_vpp_decl_write(base + 16u, 0, 24, 4, 0, 10, 0);
    fme_vpp_decl_write(base + 24u, 0, 28, 1, 0, 5, 0); // TEXCOORD0, FLOAT2
    if (with_texture_index)
        fme_vpp_decl_write(base + 32u, 0, 36, 1, 0, 5, 1); // TEXCOORD1, FLOAT2 (size, index)
    else
        fme_vpp_decl_write(base + 32u, 0, 36, 0, 0, 5, 1); // TEXCOORD1, FLOAT1 (size)
    fme_vpp_decl_write(base + 40u, 0xff, 0, 0x11, 0, 0, 0); // D3DDECL_END
}
static uint32_t fme_vpp_get_decl(uint32_t renderer, uint32_t field, int with_texture_index) {
    if (with_texture_index) fme_vpp_last_tex_indices = 1;
    else fme_vpp_last_tex_indices = 0;
    if (!ptr_ok(renderer) || !fx || !fx->call) return 0;
    uint32_t cached = rds32(renderer + field);
    if (cached) return cached;
    uint32_t device = rds32(renderer + 0x288u);
    if (!ptr_ok(device)) return 0;
    uint32_t els = fme_vpp_guest_word(&fme_vpp_decl_elems, 48u);
    uint32_t out = fme_vpp_guest_word(&fme_vpp_decl_out, 4u);
    if (!els || !out) return 0;
    fme_vpp_decl_fill(with_texture_index);
    wrs32(out, 0);
    uint32_t vt = rds32(device);
    uint32_t fn = vt ? rds32(vt + 0x158u) : 0;   // IDirect3DDevice9::CreateVertexDeclaration
    if (!fn) return 0;
    uint32_t a[3] = {device, els, out};
    uint32_t hr = fx->call(fn, 3, a);
    if ((int32_t)hr < 0) {
        wrs32(renderer + field, 0);
        fme_vpp_trace(1, (uint32_t)with_texture_index, 0, "decl kind=%d ok=0", with_texture_index);
        return 0;
    }
    uint32_t decl = rds32(out);
    wrs32(renderer + field, decl);
    fme_vpp_trace(1, (uint32_t)with_texture_index, 0, "decl kind=%d ok=%d", with_texture_index, decl != 0);
    return decl;
}
uint32_t fme_vpp_get_decl_particles(uint32_t renderer) {
    return fme_vpp_get_decl(renderer, 0x284u, 1);
}
uint32_t fme_vpp_get_decl_subtex(uint32_t renderer) {
    return fme_vpp_get_decl(renderer, 0x280u, 0);
}
int fme_vpp_stride_set(uint32_t p, uint32_t v) {
    if (!fme_vp_particles || !fme_vpp_ok(p, 4u)) return 0;
    wrs32(p, v);
    return 1;
}

// ---- Packing -------------------------------------------------------------------------------
static uint32_t fme_vpp_pack_color(uint32_t color_addr, int has_color) {
    if (!has_color) return 0xffffffffu;
    float r = fme_vpp_finite_or(rdsf(color_addr) * 255.0f, 255.0f);
    float g = fme_vpp_finite_or(rdsf(color_addr + 4u) * 255.0f, 255.0f);
    float b = fme_vpp_finite_or(rdsf(color_addr + 8u) * 255.0f, 255.0f);
    float a = fme_vpp_finite_or(rdsf(color_addr + 12u) * 255.0f, 255.0f);
    uint8_t cr = (uint8_t)(r < 0.0f ? 0.0f : r > 255.0f ? 255.0f : r);
    uint8_t cg = (uint8_t)(g < 0.0f ? 0.0f : g > 255.0f ? 255.0f : g);
    uint8_t cb = (uint8_t)(b < 0.0f ? 0.0f : b > 255.0f ? 255.0f : b);
    uint8_t ca = (uint8_t)(a < 0.0f ? 0.0f : a > 255.0f ? 255.0f : a);
    return ((uint32_t)ca << 24) | ((uint32_t)cr << 16) | ((uint32_t)cg << 8) | (uint32_t)cb;
}
static void fme_vpp_write_point_vertex(uint32_t dst, const float pos[3], const float normal[3],
                                       uint32_t color, float u, float v, float size,
                                       float tex_index, int with_index) {
    wrf(dst + 0u, pos[0]);
    wrf(dst + 4u, pos[1]);
    wrf(dst + 8u, pos[2]);
    wrf(dst + 12u, normal[0]);
    wrf(dst + 16u, normal[1]);
    wrf(dst + 20u, normal[2]);
    wrs32(dst + 24u, color);
    wrf(dst + 28u, u);
    wrf(dst + 32u, v);
    wrf(dst + 36u, size);
    if (with_index) wrf(dst + 40u, tex_index);
}
static void fme_vpp_camera(uint32_t renderer, float right[3], float up[3], float normal[3]) {
    right[0] = fme_vpp_finite_or(rdsf(renderer + 0x64cu), 0.0f);
    right[1] = fme_vpp_finite_or(rdsf(renderer + 0x650u), 0.0f);
    right[2] = fme_vpp_finite_or(rdsf(renderer + 0x654u), 0.0f);
    up[0] = fme_vpp_finite_or(rdsf(renderer + 0x658u), 0.0f);
    up[1] = fme_vpp_finite_or(rdsf(renderer + 0x65cu), 0.0f);
    up[2] = fme_vpp_finite_or(rdsf(renderer + 0x660u), 0.0f);
    normal[0] = right[1] * up[2] - right[2] * up[1];
    normal[1] = right[2] * up[0] - right[0] * up[2];
    normal[2] = right[0] * up[1] - right[1] * up[0];
}
static int fme_vpp_pack_points_common(uint32_t renderer, uint32_t sp, int with_index) {
    if (!fme_vp_particles || !ptr_ok(renderer) || !fx) return 0;
    uint32_t nargs = with_index ? 8u : 7u;
    uint32_t dst = rds32(sp + 4u), positions = rds32(sp + 8u), colors = rds32(sp + 12u);
    uint32_t radii = rds32(sp + 16u), sizes = rds32(sp + 20u), angles = rds32(sp + 24u);
    uint32_t texindices = with_index ? rds32(sp + 28u) : 0u;
    uint16_t count = (uint16_t)rds16(sp + 4u * nargs);
    uint32_t stride = with_index ? 44u : 40u;
    if (!count) {
        fme_vpp_trace(2, (uint32_t)with_index, 0, "pack points mode=%d count=0", with_index);
        return 1;
    }
    uint32_t vertex_bytes = (uint32_t)count * 4u * stride;
    if (!fme_vpp_ok(positions, (uint32_t)count * 12u) || !fme_vpp_ok(radii, (uint32_t)count * 4u) ||
        !fme_vpp_ok(sizes, (uint32_t)count * 4u) ||
        (colors && !fme_vpp_ok(colors, (uint32_t)count * 16u)) ||
        (angles && !fme_vpp_ok(angles, (uint32_t)count * 4u)) ||
        (with_index && texindices && !fme_vpp_ok(texindices, count)))
        return 0;
    if (!fme_vpp_ok(dst, vertex_bytes)) return 0;
    float right[3], up[3], normal[3];
    fme_vpp_camera(renderer, right, up, normal);
    uint32_t out = dst;
    for (uint32_t i = 0; i < count; i++) {
        float px = rdsf(positions + 12u * i), py = rdsf(positions + 12u * i + 4u),
              pz = rdsf(positions + 12u * i + 8u);
        float size = rdsf(radii + 4u * i) * rdsf(sizes + 4u * i);
        uint32_t color = colors ? fme_vpp_pack_color(colors + 16u * i, 1) : 0xffffffffu;
        float tex_index = -1.0f;
        if (with_index && texindices) tex_index = (float)rds8(texindices + i);
        float right_rot = 1.0f, up_rot = 1.0f;
        if (angles) {
            double angle = (double)rdsf(angles + 4u * i);
            float sn = (float)sin(angle), cs = (float)cos(angle);
            right_rot = sn + cs;
            up_rot = cs - sn;
        }
        float kx = (right[0] * right_rot + up[0] * up_rot) * size;
        float ky = (right[1] * right_rot + up[1] * up_rot) * size;
        float kz = (right[2] * right_rot + up[2] * up_rot) * size;
        float ux = (up[0] * right_rot - right[0] * up_rot) * size;
        float uy = (up[1] * right_rot - right[1] * up_rot) * size;
        float uz = (up[2] * right_rot - right[2] * up_rot) * size;
        float p[3];
        p[0] = px - kx; p[1] = py - ky; p[2] = pz - kz;
        fme_vpp_write_point_vertex(out, p, normal, color, 0.0f, 1.0f, size, tex_index, with_index);
        out += stride;
        p[0] = px - ux; p[1] = py - uy; p[2] = pz - uz;
        fme_vpp_write_point_vertex(out, p, normal, color, 1.0f, 1.0f, size, tex_index, with_index);
        out += stride;
        p[0] = px + kx; p[1] = py + ky; p[2] = pz + kz;
        fme_vpp_write_point_vertex(out, p, normal, color, 1.0f, 0.0f, size, tex_index, with_index);
        out += stride;
        p[0] = px + ux; p[1] = py + uy; p[2] = pz + uz;
        fme_vpp_write_point_vertex(out, p, normal, color, 0.0f, 0.0f, size, tex_index, with_index);
        out += stride;
    }
    fme_vpp_trace(2, (uint32_t)with_index, 0, "pack points mode=%d count=%u stride=%u",
                  with_index, (unsigned)count, (unsigned)stride);
    return 1;
}
void fme_vpp_pack_points(uint32_t renderer, uint32_t sp) {
    fme_vpp_pack_points_common(renderer, sp, 1);
}
void fme_vpp_pack_points_subtex(uint32_t renderer, uint32_t sp) {
    fme_vpp_pack_points_common(renderer, sp, 0);
}

// BSStripPSysData::VertexData packing with the extended size/texture index TEXCOORD1.
struct FmeVppStripPoint {
    float point[3];       // +0x00
    float vertex[4][3];   // +0x0c
    float dir[3];         // +0x3c
    float normal[2][3];   // +0x48
    float velocity[3];    // +0x60
    float color[4];       // +0x6c
    float size;           // +0x7c
    float radii;          // +0x80
};
struct FmeVppStrip {
    uint32_t point_list;  // +0x00
    uint16_t point_count; // +0x04
    uint16_t highest;     // +0x06
    uint32_t max8;        // +0x08
    uint32_t max_c;       // +0x0c
    uint16_t max_points;  // +0x10
    uint16_t pad;         // +0x12
    int32_t first_index;  // +0x14
    int32_t last_index;   // +0x18
    float last_time;      // +0x1c
};
static uint32_t fme_vpp_strip_vertex(uint32_t dst, const float pos[3], const float normal[3],
                                     uint32_t color, float u, float v, float size,
                                     float tex_index, uint32_t *out) {
    wrf(dst + 0u, pos[0]);
    wrf(dst + 4u, pos[1]);
    wrf(dst + 8u, pos[2]);
    wrf(dst + 12u, normal[0]);
    wrf(dst + 16u, normal[1]);
    wrf(dst + 20u, normal[2]);
    wrs32(dst + 24u, color);
    wrf(dst + 28u, u);
    wrf(dst + 32u, v);
    wrf(dst + 36u, size);
    if (tex_index < 0.0f) {
        *out = dst + 40u;
    } else {
        wrf(dst + 40u, tex_index);
        *out = dst + 44u;
    }
    return 1;
}
static int fme_vpp_idx16(uint32_t *cursor, uint16_t value) {
    if (!fme_vpp_ok(*cursor, 2u)) return 0;
    wrs16(*cursor, value);
    *cursor += 2u;
    return 1;
}
uint32_t fme_vpp_pack_strips(uint32_t renderer, uint32_t sp) {
    (void)renderer;
    uint32_t vertex = rds32(sp + 4u), indices = rds32(sp + 8u);
    uint32_t strip_data = rds32(sp + 12u), vcount_p = rds32(sp + 16u),
             icount_p = rds32(sp + 20u);
    if (!fme_vp_particles || !fme_vpp_ok(vcount_p, 4u) || !fme_vpp_ok(icount_p, 4u)) return 0;
    wrs32(vcount_p, 0);
    wrs32(icount_p, 0);
    if (!fme_vpp_ok(strip_data, 0x90u)) return 0;
    uint32_t texindices = rds32(strip_data + 0x64u);
    uint16_t strip_count = rds16(strip_data + 0x50u);
    uint32_t strip_list = rds32(strip_data + 0x7cu);
    if (!fme_vpp_ok(strip_list, (uint32_t)strip_count * 0x20u)) return 0;
    if (!vertex || !indices) return 0;
    uint32_t cur_vb = vertex, cur_ib = indices;
    uint32_t vertex_count = 0, index_count = 0;
    uint16_t cur_vertex = 0;
    int first_strip = 1;
    for (uint16_t si = 0; si < strip_count; si++) {
        uint32_t strip_addr = strip_list + 0x20u * si;
        uint16_t point_count = rds16(strip_addr + 4u);
        uint16_t highest = rds16(strip_addr + 6u);
        uint16_t max_points = rds16(strip_addr + 0x10u);
        uint32_t points = rds32(strip_addr);
        if (point_count >= 2) {
            if (!first_strip) {
                if (!fme_vpp_idx16(&cur_ib, (uint16_t)(cur_vertex - 1u)) ||
                    !fme_vpp_idx16(&cur_ib, cur_vertex))
                    return 0;
                index_count += 2u;
            } else {
                first_strip = 0;
            }
            if (!max_points || !fme_vpp_ok(points, (uint32_t)point_count * 0x84u)) return 0;
            float delta = highest > 1 ? 1.0f / ((float)highest - 1.0f) : 0.0f;
            float cur_u = 0.0f;
            uint16_t point_index = (uint16_t)rds32(strip_addr + 0x14u);
            uint16_t strip_start = (uint16_t)(cur_vertex + 2u);
            uint32_t tex_index_byte = texindices ? rds8(texindices + si) : 0;
            for (uint16_t pi = 0; pi < point_count; pi++) {
                uint32_t p = points + 0x84u * (uint32_t)point_index;
                uint32_t color = 0xffffffffu;
                if (rds32(strip_data + 0x28u))
                    color = fme_vpp_pack_color(p + 0x6cu, 1);
                float size = rdsf(p + 0x7cu) * rdsf(p + 0x80u);
                float tex_index = texindices ? (float)tex_index_byte : -1.0f;
                uint32_t next_vb = 0;
                const float *pos = &((const struct FmeVppStripPoint *)gp(p))->vertex[0][0];
                const float *nrm = &((const struct FmeVppStripPoint *)gp(p))->normal[0][0];
                if (!fme_vpp_strip_vertex(cur_vb, &pos[0], &nrm[0], color, cur_u, 0.0f, size,
                                          tex_index, &next_vb))
                    return 0;
                cur_vb = next_vb;
                if (!fme_vpp_strip_vertex(cur_vb, &pos[3], &nrm[0], color, cur_u, 1.0f, size,
                                          tex_index, &next_vb))
                    return 0;
                cur_vb = next_vb;
                if (!fme_vpp_strip_vertex(cur_vb, &pos[6], &nrm[3], color, cur_u, 0.0f, size,
                                          tex_index, &next_vb))
                    return 0;
                cur_vb = next_vb;
                if (!fme_vpp_strip_vertex(cur_vb, &pos[9], &nrm[3], color, cur_u, 1.0f, size,
                                          tex_index, &next_vb))
                    return 0;
                cur_vb = next_vb;
                if (!fme_vpp_idx16(&cur_ib, cur_vertex) ||
                    !fme_vpp_idx16(&cur_ib, (uint16_t)(cur_vertex + 1u)))
                    return 0;
                cur_vertex = (uint16_t)(cur_vertex + 4u);
                index_count += 2u;
                cur_u += delta;
                point_index = (uint16_t)((point_index + 1u) % max_points);
            }
            if (!fme_vpp_idx16(&cur_ib, (uint16_t)(cur_vertex - 3u)) ||
                !fme_vpp_idx16(&cur_ib, strip_start))
                return 0;
            index_count += 2u;
            for (uint16_t pi = 0; pi < point_count; pi++) {
                if (!fme_vpp_idx16(&cur_ib, strip_start) ||
                    !fme_vpp_idx16(&cur_ib, (uint16_t)(strip_start + 1u)))
                    return 0;
                strip_start = (uint16_t)(strip_start + 4u);
                index_count += 2u;
            }
            vertex_count += 4u * (uint32_t)point_count;
        }
    }
    (void)cur_vb;
    wrs32(vcount_p, vertex_count);
    wrs32(icount_p, index_count);
    fme_vpp_trace(3, texindices != 0, 0, "pack strips strips=%u verts=%u indices=%u stride=%u",
                  (unsigned)strip_count, vertex_count, index_count, texindices ? 44u : 40u);
    return index_count;
}

// ---- Soft pixel shaders and BSShaderNoLighting hooks ----------------------------------------
static uint32_t fme_vpp_soft_name_va(unsigned i) {
    if (i >= FME_VPP_SOFT_COUNT) return 0;
    if (!fme_vpp_name_guest[i]) {
        uint32_t g = gcalloc(1, 32u);
        if (!g) return 0;
        memcpy(gp(g), fme_vpp_soft_names[i], strlen(fme_vpp_soft_names[i]) + 1u);
        fme_vpp_name_guest[i] = g;
    }
    return fme_vpp_name_guest[i];
}
static uint32_t fme_vpp_renderer(void) {
    uint32_t r = rds32(0x11c73b4u);
    if (!ptr_ok(r)) r = rds32(0x11f9508u);
    return ptr_ok(r) ? r : 0;
}
static void fme_vpp_release_ref(uint32_t obj) {
    if (!obj || obj >= 0xff000000u || obj < 0x1000u || !fx || !fx->call_this) return;
    uint32_t refs = rds32(obj + 4u);
    if (!refs) return;
    refs--;
    wrs32(obj + 4u, refs);
    if (refs) return;
    uint32_t vt = rds32(obj);
    uint32_t del = vt ? rds32(vt + 4u) : 0;
    if (del) fx->call_this(del, obj, 0, NULL);
}
static uint32_t fme_vpp_create_soft_ps(unsigned i) {
    uint32_t renderer = fme_vpp_renderer();
    uint32_t name_va = fme_vpp_soft_name_va(i);
    if (!renderer || !name_va || !fx || !fx->call || !fx->call_this) return 0;
    uint32_t raw = fme_shader_get(name_va);
    if (!raw) return 0;
    uint32_t device = rds32(renderer + 0x288u);
    if (!ptr_ok(device)) return 0;
    uint32_t vt = rds32(device);
    uint32_t create = vt ? rds32(vt + 0x1a8u) : 0;   // IDirect3DDevice9::CreatePixelShader
    if (!create) return 0;
    uint32_t out = fme_vpp_guest_word(&fme_vpp_decl_out, 4u);
    if (!out) return 0;
    wrs32(out, 0);
    uint32_t a[3] = {device, raw + 0x104u, out};
    uint32_t hr = fx->call(create, 3, a);
    if ((int32_t)hr < 0) return 0;
    uint32_t d3d_ps = rds32(out);
    if (!d3d_ps) return 0;
    uint32_t obj = gcalloc(1, 0x30u);
    if (!obj) return 0;
    uint32_t renderer_arg = renderer;
    fx->call_this(0xbe08f0u, obj, 1, &renderer_arg);   // NiD3DPixelShader ctor(this, renderer)
    uint32_t ovt = rds32(obj);
    uint32_t set_handle = ovt ? rds32(ovt + 0x80u) : 0;
    uint32_t set_name = ovt ? rds32(ovt + 0x54u) : 0;
    if (!set_handle || !set_name) {
        fme_vpp_release_ref(obj);
        return 0;
    }
    fx->call_this(set_handle, obj, 1, &d3d_ps);
    fx->call_this(set_name, obj, 1, &name_va);
    wrs32(obj + 4u, rds32(obj + 4u) + 1u);
    return obj;
}
void fme_vpp_load_shaders(uint32_t thisp) {
    if (!fme_vp_particles || !ptr_ok(thisp) || !fx || !fx->call_this) return;
    fx->call_this(0xbc5c40u, thisp, 0, NULL);   // BSShaderNoLighting::LoadShaders
    unsigned ok = 0, failed = 0;
    for (unsigned i = 0; i < FME_VPP_SOFT_COUNT; i++) {
        uint32_t obj = fme_vpp_create_soft_ps(i);
        uint32_t old = fme_vpp_soft_ps[i];
        fme_vpp_soft_ps[i] = obj;
        if (old != obj) fme_vpp_release_ref(old);
        if (obj) ok++;
        else failed++;
    }
    fme_vpp_trace(4u, ok, failed, "shaders loaded=%u failed=%u", ok, failed);
}
static void fme_vpp_release_stage(uint32_t stage) {
    if (!ptr_ok(stage) || !fx || !fx->call_this) return;
    uint32_t refs = rds32(stage + 0x60u);
    if (!refs) return;
    refs--;
    wrs32(stage + 0x60u, refs);
    if (refs) return;
    fx->call_this(0xe7ecd0u, stage, 0, NULL);   // NiD3DTextureStage::ReturnStageToPool
}
uint32_t fme_vpp_load_stages(uint32_t thisp) {
    uint32_t r = 0;
    if (ptr_ok(thisp) && fx && fx->call_this) r = fx->call_this(0xbc77e0u, thisp, 0, NULL);
    if (!fme_vp_particles || !ptr_ok(thisp) || !fx || !fx->call || !fx->call_this) return r;
    uint32_t slot = fme_vpp_guest_word(&fme_vpp_stage_slot, 4u);
    if (!slot) return r;
    unsigned added = 0;
    for (unsigned i = 0; i < 22u; i++) {
        uint32_t pass = rds32(thisp + 0x6cu + 4u * i);
        if (!ptr_ok(pass)) continue;
        uint32_t stage_num = rds32(pass + 0x14u);   // NiD3DPass::m_uiCurrentStage
        uint32_t arg = slot;
        fx->call(0xe7edf0u, 1, &arg);   // NiD3DTextureStage::CreateNewStage(NiD3DTextureStagePtr&)
        uint32_t stage = rds32(slot);
        if (!ptr_ok(stage)) continue;
        uint32_t sprop[5] = {stage, stage_num, 0u, 1u, 0u}; // CLAMP_S_CLAMP_T, D3DTEXF_POINT, false
        fx->call(0xbe0cf0u, 5, sprop);
        uint32_t sargs[2] = {stage_num, stage};
        fx->call_this(0xe802b0u, pass, 2, sargs);
        added++;
    }
    uint32_t last = rds32(slot);
    wrs32(slot, 0);
    fme_vpp_release_stage(last);
    fme_vpp_trace(5u, added, 0, "stages passes=%u", added);
    return r;
}
static uint32_t fme_vpp_depth_stage(uint32_t pass) {
    if (!fme_vpp_ok(pass, 0x2au)) return 0;
    uint32_t count = rds32(pass + 0x18u), capacity = rds16(pass + 0x28u);
    uint32_t base = rds32(pass + 0x24u);
    if (!count || count > UINT16_MAX || (capacity && count > capacity) ||
        !fme_vpp_ok(base, count * 4u)) return 0;
    uint32_t stage = rds32(base + 4u * (count - 1u));
    return fme_vpp_ok(stage, 12u) ? stage : 0;
}
void fme_vpp_setup_textures(uint32_t thisp, uint32_t prop_state) {
    int save_guard = fme_vpp_guard;
    fme_vpp_guard = 1;
    uint32_t prop = prop_state;
    if (fx && fx->call_this) fx->call_this(0xbc8d40u, thisp, 1, &prop);
    fme_vpp_guard = save_guard;
    if (!fme_vp_particles || !fx || !fx->call_this) return;
    uint32_t pass_type = rds32(0x11f91e4u);
    if (pass_type < 66u || pass_type > 87u) return;
    uint32_t pass = rds32(0x126f74cu);
    uint32_t stage = fme_vpp_depth_stage(pass);
    if (!stage) return;
    uint32_t count = rds32(pass + 0x18u);
    uint32_t depth = fme_depth_resolve ? fme_dr_get_depth_texture() : 0;
    if (!depth) return;
    wrs32(stage + 8u, depth);   // NiD3DTextureStage::m_pkTexture
    uint32_t filter = 0u;       // NiTexturingProperty::FILTER_NEAREST
    fx->call_this(0xe7def0u, stage, 1, &filter);
    uint32_t allow = 0u;
    fx->call_this(0xe7eb00u, stage, 1, &allow);
    fme_vpp_trace(6u, pass_type, count, "setup pass=%u stage=%u depth=1", pass_type, count);
}
static int fme_vpp_set_render_ps(uint32_t handle) {
    if (!fx || !fx->call_this || !ptr_ok(handle)) return 0;
    uint32_t rs = rds32(0x126f728u);
    uint32_t vt = ptr_ok(rs) ? rds32(rs) : 0;
    uint32_t fn = vt ? rds32(vt + 0x7cu) : 0;   // NiD3DRenderState::SetPixelShader
    if (!fn) return 0;
    uint32_t a[2] = {handle, 0};
    fx->call_this(fn, rs, 2, a);
    return 1;
}
void fme_vpp_post_render_setup(uint32_t thisp, uint32_t prop_state) {
    int save_guard = fme_vpp_guard;
    fme_vpp_guard = 1;
    uint32_t prop = prop_state;
    if (fx && fx->call_this) fx->call_this(0xbc8d90u, thisp, 1, &prop);
    fme_vpp_guard = save_guard;
    if (!fme_vp_particles || !ptr_ok(thisp)) return;
    uint32_t pass = rds32(0x126f74cu);
    if (!ptr_ok(pass)) return;
    uint32_t current = rds32(pass + 0x44u);   // NiD3DPass::m_spPixelShader
    if (!current) return;
    for (unsigned i = 0; i < FME_VPP_SOFT_COUNT; i++) {
        uint32_t base = rds32(thisp + 0x154u + 4u * i);
        if (ptr_ok(base) && current == base) {
            fme_vpp_set_render_ps(rds32(base + 0x2cu));
            break;
        }
    }
}
static uint32_t fme_vpp_get_softscale_extra(uint32_t geo) {
    if (!ptr_ok(geo) || !fx || !fx->call_this) return 0;
    uint32_t slot = fme_vpp_guest_word(&fme_vpp_extra_slot, 4u);
    if (!slot) return 0;
    if (!rds32(slot)) {
        uint32_t name = gstrdup("VPSoftScale");
        if (!name) return 0;
        uint32_t arg = name;
        fx->call_this(0x438170u, slot, 1, &arg); // NiFixedString::NiFixedString(const char*)
        gfree(name);
        if (!rds32(slot)) return 0;
    }
    uint32_t key = slot;
    return fx->call_this(0xa5bdd0u, geo, 1, &key); // NiObjectNET::GetExtraData(const NiFixedString&)
}
void fme_vpp_depth_constants(float nearf, float farf, int reversed, float out[4]) {
    // Soft shader: viewZ = DepthConstants.w / (depth * DepthConstants.z + DepthConstants.x).
    // Reverse-Z maps near to 1 and far to 0; Forward-Z maps near to 0 and far to 1.
    if (reversed) {
        out[0] = nearf;
        out[1] = farf;
        out[2] = farf - nearf;
        out[3] = nearf * farf;
    } else {
        out[0] = farf;
        out[1] = nearf;
        out[2] = nearf - farf;
        out[3] = nearf * farf;
    }
}
void fme_vpp_update_constants(uint32_t thisp, uint32_t prop_state) {
    int save_guard = fme_vpp_guard;
    fme_vpp_guard = 1;
    uint32_t prop = prop_state;
    if (fx && fx->call_this) fx->call_this(0xbc9a50u, thisp, 1, &prop);
    fme_vpp_guard = save_guard;
    if (!fme_vp_particles || !ptr_ok(thisp) || !ptr_ok(prop_state) || !fx || !fx->call || !fx->call_this)
        return;
    uint32_t pass_type = rds32(0x11f91e4u);
    if (pass_type < 66u || pass_type > 87u) return;
    uint32_t pass = rds32(0x126f74cu);
    if (!ptr_ok(pass)) return;
    uint32_t shader_prop = rds32(prop_state + 0xcu);
    if (!ptr_ok(shader_prop)) return;
    int soft = (rds32(shader_prop + 0x24u) >> 30) & 1;   // BSShaderProperty::BSSP_UNK9 (IsSoft)
    if (pass_type >= 82u && pass_type <= 87u) soft = 1;
    uint32_t alpha = rds32(prop_state);
    if (alpha && ptr_ok(alpha)) soft &= (rds16(alpha + 0x18u) & 1) != 0;
    else soft = 0;
    if (!soft) return;
    // Retain the engine shader until the depth stage and all constants are ready.
    uint32_t stage = fme_vpp_depth_stage(pass);
    if (!stage || !fme_depth_resolve || !fme_dr_intz || rds32(stage + 8u) != fme_dr_intz) return;
    uint32_t current = rds32(pass + 0x44u);   // NiD3DPass::m_spPixelShader
    int swap = -1;
    if (current) {
        for (unsigned i = 0; i < FME_VPP_SOFT_COUNT; i++) {
            if (current == rds32(thisp + 0x154u + 4u * i) && fme_vpp_soft_ps[i]) {
                swap = (int)i;
                break;
            }
        }
    }
    uint32_t renderer = fme_vpp_renderer();
    if (!renderer) return;
    uint32_t device = rds32(renderer + 0x288u);
    if (!ptr_ok(device)) return;
    uint32_t dvt = rds32(device);
    uint32_t set_vs = dvt ? rds32(dvt + 0x178u) : 0;   // SetVertexShaderConstantF
    uint32_t set_ps = dvt ? rds32(dvt + 0x1b4u) : 0;   // SetPixelShaderConstantF
    uint32_t scene = rds32(0x11deb7cu);
    uint32_t cam = ptr_ok(scene) ? rds32(scene + 0xacu) : 0;
    uint32_t render_pass = rds32(0x11f91e0u);
    uint32_t geo = ptr_ok(render_pass) ? rds32(render_pass) : 0;
    if (!ptr_ok(cam) || !ptr_ok(geo)) return;
    float nearf = rdsf(cam + 0xecu), farf = rdsf(cam + 0xf0u);
    if (!isfinite(nearf) || !isfinite(farf) || nearf <= 0.0f || farf <= nearf) return;
    uint32_t bound = rds32(geo + 0x20u);
    if (!ptr_ok(bound)) bound = 0x11f4288u;
    float fsize = fme_vpp_finite_or(rdsf(bound + 0xcu), 0.0f);
    float soft_scale = 0.25f;
    uint32_t extra = fme_vpp_get_softscale_extra(geo);
    if (ptr_ok(extra)) {
        float v = rdsf(extra + 0xcu);   // NiFloatExtraData::m_fValue
        if (isfinite(v)) soft_scale = v;
    }
    uint32_t sw = fx->call_this(0xb6c1a0u, renderer, 0, NULL);
    uint32_t sh = fx->call_this(0xb6c1d0u, renderer, 0, NULL);
    if (!sw || !sh) return;
    if (!set_vs || !set_ps) return;
    uint32_t vsbuf = fme_vpp_guest_word(&fme_vpp_vsconst_buf, 16u);
    uint32_t psbuf = fme_vpp_guest_word(&fme_vpp_psconst_buf, 32u);
    if (!vsbuf || !psbuf) return;
    wrf(vsbuf, fsize);
    wrf(psbuf + 0u, soft_scale);
    wrf(psbuf + 4u, 0.0f);
    wrf(psbuf + 8u, 1.0f / (float)sw);
    wrf(psbuf + 12u, 1.0f / (float)sh);
    float depth[4];
    fme_vpp_depth_constants(nearf, farf, fme_lod_flicker_fix != 0, depth);
    for (unsigned i = 0; i < 4u; i++) wrf(psbuf + 16u + 4u * i, depth[i]);
    uint32_t a_vs[4] = {device, 41u, vsbuf, 1u};
    uint32_t a_c8[4] = {device, 8u, psbuf, 1u};
    uint32_t a_c9[4] = {device, 9u, psbuf + 16u, 1u};
    if ((int32_t)fx->call(set_vs, 4, a_vs) < 0 ||
        (int32_t)fx->call(set_ps, 4, a_c8) < 0 ||
        (int32_t)fx->call(set_ps, 4, a_c9) < 0) return;
    if (swap >= 0 && !fme_vpp_set_render_ps(rds32(fme_vpp_soft_ps[swap] + 0x2cu))) return;
    fme_vpp_trace(7u, (uint32_t)(swap + 1), (pass_type << 1) | (fme_lod_flicker_fix != 0),
                  "update pass=%u soft=1 swap=%d scale=%.4f near=%.3f far=%.3f rev=%u "
                  "depth=(%.3f,%.3f,%.3f,%.3f) size=%.3f screen=%ux%u",
                  pass_type, swap, soft_scale, nearf, farf, (unsigned)(fme_lod_flicker_fix != 0),
                  depth[0], depth[1], depth[2], depth[3], fsize, sw, sh);
}
// Keep references to the two lock call-site hooks: they receive the pushed arguments and the
// original NiDX9VertexBufferManager::Lock thunk in ECX. The size scaling reflects the new stride.
uint32_t fme_vpp_lock_vb(uint32_t manager, uint32_t sp) {
    if (!fme_vp_particles || !fx || !fx->call_this) return 0;
    uint32_t a[4] = {rds32(sp), rds32(sp + 4u), rds32(sp + 8u), rds32(sp + 12u)};
    uint32_t old_size = a[2];
    if (fme_vpp_last_tex_indices)
        a[2] = (old_size / 40u) * 44u;
    else
        a[2] = (old_size / 36u) * 40u;
    fme_vpp_trace(8u, (uint32_t)(fme_vpp_last_tex_indices != 0), 0,
                  "lock tex=%d in=%u out=%u", fme_vpp_last_tex_indices ? 1 : 0, old_size, a[2]);
    return fx->call_this(0xe8bff0u, manager, 4, a);
}

// The mod's scripts (Project Nevada Core and Rebalance) use eight commands of the plugin it ships. Layouts are the
// game's own: BGSProjectile 0x84 is its BGSExplosion (TESBoundObject 0x30 on; TESFullName 0x30, TESModel 0x3c,
// BGSPreloadable 0x54, BGSDestructibleObjectForm 0x58, then flags 0x60). BGSExplosion 0x30 on: TESFullName 0x30,
// TESModel 0x3c, TESEnchantableForm 0x54, BGSPreloadable 0x64, TESImageSpaceModifiableForm 0x68, placed object
// 0x70, then force 0x74, damage 0x78, radius 0x7c (xNVSE's GameForms.h and CommonLibNV's BGSExplosionData agree).
enum { FT_PROJ = 0x33, FT_EXPL = 0x51 };
// the form a command works on: its argument, else the calling reference (Project Nevada's own readers take the base
// object as the first parameter, so the reference forms are unwrapped to theirs). A pointer that is not one is 0.
static uint32_t pn_form(const FMEArg *arg, const FMECall *c) {
    uint32_t f = arg && arg->type != FME_PARAM_ABSENT ? arg->u : 0;
    if (!f && c) f = c->this_obj;
    if (!ptr_ok(f)) return 0;
    if (FORM_TYPE(f) >= 58 && FORM_TYPE(f) <= 64) f = rds32(f + 0x20);   // a reference: its base form
    return ptr_ok(f) ? f : 0;
}
static float pn_num(const FMEArg *a) {
    return a->type == FME_PARAM_FLOAT ? a->f : (float)(int32_t)a->u;
}
static int c_pn_proj_explosion(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t p = pn_form(&a[0], c);
    if (p && FORM_TYPE(p) == FT_PROJ) ret_fid(r, rds32(p + 0x84));
    return 1;
}
static int c_pn_explosion_force(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t e = pn_form(&a[0], c);
    if (e && FORM_TYPE(e) == FT_EXPL) *r = rdsf(e + 0x74);
    return 1;
}
static int c_pn_explosion_damage(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t e = pn_form(&a[0], c);
    if (e && FORM_TYPE(e) == FT_EXPL) *r = rdsf(e + 0x78);
    return 1;
}
static int c_pn_set_explosion_force(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = pn_form(&a[1], c);
    if (e && FORM_TYPE(e) == FT_EXPL) wrsf(e + 0x74, pn_num(&a[0]));
    return 1;
}
static int c_pn_set_explosion_damage(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = pn_form(&a[1], c);
    if (e && FORM_TYPE(e) == FT_EXPL) wrsf(e + 0x78, pn_num(&a[0]));
    return 1;
}
// PN_ListClear list: ListClear under Project Nevada's opcode (fme_nvse_input.c empties the list)
int fme_nvse_list_clear(const FMECall *c, double *r);
static int c_pn_listclear(const FMECall *c, double *r) {
    return fme_nvse_list_clear(c, r);
}
// Get/SetConditionDamagePenalty (Project Nevada Rebalance; jip_fn_miscellaneous.h and patches_game.h read): the factor
// the game's damage formula takes off a weapon's damage as its condition falls below 40%. The plugin patches the
// formula itself; here the value is kept for the two commands (nothing reads it back into the game's own damage code
// yet), which is what a mod reading it after setting it sees.
static float pn_cond_dmg_penalty = 0.67f;   // Project Nevada's own default
static int c_pn_get_cond_dmg(const FMECall *c, double *r) {
    (void)c;
    *r = pn_cond_dmg_penalty;
    return 1;
}
static int c_pn_set_cond_dmg(const FMECall *c, double *r) {
    ARGS(1);
    pn_cond_dmg_penalty = a[0].type == FME_PARAM_FLOAT ? a[0].f : (float)(int32_t)a[0].u;
    *r = pn_cond_dmg_penalty;
    return 1;
}

// ---- Just Assorted Mods: the JIP LN NVSE and JohnnyGuitar NVSE commands it calls ------------------
// SetIdleAnimPath idle "path": TESIdleForm 0x18 is its TESModelAnim (a TESModel: BaseFormComponent +4, so the model's
// BSString nifPath {char *data, uint16 length, uint16 capacity} sits at 0x18 + 4 = 0x1c). Written through the game's
// own BSString::Set (0x4037f0, the same call fme_nvse_strings.c makes for form paths).
#define FNV_BSSTRING_SET 0x004037f0u
enum { FT_IDLE = 0x48 };
static int c_setidleanimpath(const FMECall *c, double *r) {
    ARGS(2);
    if (!ptr_ok(a[0].u) || FORM_TYPE(a[0].u) != FT_IDLE) return 1;
    uint32_t g = gstrdup(a[1].s), z[2] = {g, 0};
    fx->call_this(FNV_BSSTRING_SET, a[0].u + 0x1c, 2, z);
    gfree(g);
    *r = 1;
    return 1;
}
// StopIdle on an actor: BaseProcess (actor +0x68) virtual 0xd8 is BaseProcess::StopIdle(actor) (xNVSE's GameProcess.h),
// which clears the idle being played and the one queued. Anything without a process is left alone.
static int c_stopidle(const FMECall *c, double *r) {
    uint32_t actor = c->this_obj ? c->this_obj : rds32(FNV_PLAYER_PTR);
    *r = 1;
    uint32_t proc = actor_ref(actor) ? rds32(actor + 0x68) : 0;
    uint32_t vt = ptr_ok(proc) ? rds32(proc) : 0;
    if (ptr_ok(vt)) fx->call_this(rds32(vt + 0xd8), proc, 1, &actor);
    return 1;
}

// ---- NiAVObject / NiNode walking: GetNifBlockTranslation, GetAnimSequenceFrequency, PlayAnimSequence ----
// NiObjectNET: name (a NiFixedString's char *) +8, controller list +0xc. NiAVObject: parent +0x18, flags +0x30, local
// NiTransform +0x34, world +0x68 (a NiTransform is a 0x24 rotation then its translation, so local translate 0x58 and
// world translate 0x8c; JIP LN NVSE's netimmerse.h and CommonLibNV's NiAVObject.h agree). NiNode: children +0x9c, a
// NiTArray {data +4, capacity +8, firstFree +0xa, numObjs +0xc}. Every read here is bounds-checked: a scene graph
// belongs to the game and a command must never take it on faith.

static uint32_t nif_root(uint32_t ref) {   // the reference's 3D: render state +0x64, its NiNode +0x14
    uint32_t rs = ref ? rds32(ref + 0x64) : 0;
    return ptr_ok(rs) ? rds32(rs + 0x14) : 0;
}
static int ni_name_is(uint32_t node, const char *name) {
    uint32_t n = rds32(node + 8);
    return n && ptr_ok(n) && name && name[0] && !strcasecmp((const char *)gp(n), name);
}
static uint32_t ni_children_data(uint32_t node, uint32_t *count) {   // a NiNode's children, 0 when it isn't one
    uint32_t vt = rds32(node), data, cap, first, objs;
    *count = 0;
    if (!ptr_ok(vt)) return 0;
    // virtual 3 (vtbl + 0xc) is NiObject::GetAsNiNode: the object itself, or 0 when it isn't a node
    if (!ptr_ok(fx->call_this(rds32(vt + 0xc), node, 0, NULL))) return 0;
    data = rds32(node + 0xa0);
    cap = rds16(node + 0xa4);
    first = rds16(node + 0xa6);
    objs = rds16(node + 0xa8);
    if (!ptr_ok(data) || !cap) return 0;
    *count = first && first <= cap ? first : objs && objs <= cap ? objs : 0;
    return *count ? data : 0;
}
// the block by name, depth first. depth and the child count are capped: a malformed graph can never run away
static uint32_t nif_find_block(uint32_t node, const char *name, int depth) {
    if (!ptr_ok(node) || depth > 64 || !name || !name[0]) return 0;
    if (ni_name_is(node, name)) return node;
    uint32_t count = 0, data = ni_children_data(node, &count);
    if (!data) return 0;
    if (count > 256) count = 256;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t child = rds32(data + 4u * i);
        uint32_t hit = nif_find_block(child, name, depth + 1);
        if (hit) return hit;
    }
    return 0;
}
// JIP pcNode bit 0 selects the third-person tree and bit 1 the first-person tree.
static uint32_t vnv_root(uint32_t ref, unsigned pc) {
    if (!ref) return 0;
    if (ref == player() && pc && !(pc & 1)) return rds32(ref + 0x694);
    return nif_root(ref);
}
// GetNifBlockTranslation blockName [getWorld] [pcNode].
static int c_getnifblocktranslation(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t block = nif_find_block(vnv_root(c->this_obj, a[2].u), a[0].s, 0);
    if (!block) return 1;
    uint32_t off = HAS(1) && a[1].u ? 0x8cu : 0x58u;   // the world translate, or the local one
    float t[3] = {rdsf(block + off), rdsf(block + off + 4), rdsf(block + off + 8)};
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    for (int i = 0; i < 3; i++) {
        Val v = {.type = V_NUM, .n = (double)t[i]};
        fme_arr_push(id, &v);
    }
    return 1;
}
// The NiControllerManager on a node's controller chain (NiObjectNET +0xc; NiTimeController's m_spNext is +0x30 in
// FNV's layout: flags 8, frequency 0xc, ... target 0x2c, next 0x30). A controller is a manager when its class says so:
// virtual 2 (vtbl + 8) is NiObject::GetType, whose NiRTTI {const char *name, NiRTTI *parent} names the class and its
// bases - "NiControllerManager" here, its 0x34 NiTArray of NiControllerSequence then at +0x34.
static int ni_is_type(uint32_t obj, const char *cls) {
    uint32_t vt = ptr_ok(obj) ? rds32(obj) : 0;
    if (!ptr_ok(vt)) return 0;
    uint32_t rtti = fx->call_this(rds32(vt + 8), obj, 0, NULL);
    for (int i = 0; i < 24 && ptr_ok(rtti); i++) {   // the class and its bases, never a cycle that never ends
        uint32_t nm = rds32(rtti);
        if (nm && ptr_ok(nm) && !strcmp((const char *)gp(nm), cls)) return 1;
        rtti = rds32(rtti + 4);
    }
    return 0;
}
static uint32_t ni_manager(uint32_t node) {
    uint32_t ctl = ptr_ok(node) ? rds32(node + 0xc) : 0;
    for (int i = 0; i < 32 && ptr_ok(ctl); i++) {
        if (ni_is_type(ctl, "NiControllerManager")) return ctl;
        ctl = rds32(ctl + 0x30);
    }
    return 0;
}
// a manager's sequences: its NiTArray at +0x34 (data +4, capacity +8, firstFree +0xa, numObjs +0xc), the count capped
static uint32_t ni_sequences(uint32_t mgr, uint32_t *count) {
    uint32_t data = mgr ? rds32(mgr + 0x38) : 0, cap = mgr ? rds16(mgr + 0x3c) : 0, first = mgr ? rds16(mgr + 0x3e) : 0;
    *count = 0;
    if (!ptr_ok(data) || !cap) return 0;
    *count = first && first <= cap ? first : cap;
    if (*count > 1024) *count = 1024;
    return data;
}
// a sequence by name: each naming itself at +8 (a NiFixedString)
static uint32_t ni_find_sequence(uint32_t mgr, const char *name) {
    uint32_t count = 0, data = ni_sequences(mgr, &count);
    if (!data || !name || !name[0]) return 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t seq = rds32(data + 4u * i);
        if (!ptr_ok(seq)) continue;
        uint32_t nm = rds32(seq + 8);
        if (nm && ptr_ok(nm) && !strcasecmp((const char *)gp(nm), name)) return seq;
    }
    return 0;
}
// GetAnimSequenceFrequency sequence: the sequence's frequency (its m_fFrequency at +0x28). -1 when there is no such
// sequence, which is what JAM tests for.
static int c_getanimseqfrequency(const FMECall *c, double *r) {
    ARGS(1);
    *r = -1;
    uint32_t seq = ni_find_sequence(ni_manager(nif_root(c->this_obj)), a[0].s);
    if (seq) *r = rdsf(seq + 0x28);
    return 1;
}
// PlayAnimSequence sequence [node]: the sequence found and started, with the other running sequences deactivated first
// (as JIP does, leaving the special-idle sequences alone). NiControllerSequence::Play is not a virtual: the game's
// 0xa34f20 takes the sequence, a blend flag and weight, two ease times, a transition flag and a priority, and returns
// whether it started (JIP LN NVSE's netimmerse.cpp). What Play adds afterwards is done here too: the sequence's offset
// (+0x48) set to -FLT_MAX, and its manager marked for an update (a flag byte at +8). 1 once started.
static int c_playanimsequence(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t root = nif_root(c->this_obj), mgr, seq, count = 0, data;
    if (HAS(1) && a[1].s[0]) {
        uint32_t node = nif_find_block(root, a[1].s, 0);
        if (node) root = node;
    }
    mgr = ni_manager(root);
    seq = ni_find_sequence(mgr, a[0].s);
    if (!seq) return 1;
    data = ni_sequences(mgr, &count);
    for (uint32_t i = 0; data && i < count; i++) {   // everything else stops, bar the idles
        uint32_t other = rds32(data + 4u * i), nm = ptr_ok(other) ? rds32(other + 8) : 0;
        if (!nm || !ptr_ok(nm) || !strncasecmp((const char *)gp(nm), "Idle", 4)) continue;
        uint32_t da[2] = {0, 0};                                  // ease-out time, transition
        fx->call_this(rds32(rds32(other) + 0x8c), other, 2, da);   // virtual 0x23: Deactivate
    }
    uint32_t pa[6] = {0x64, 1, fbits(1.0f), 0, 0, 0};   // priority, blend, weight, ease-in, ease-out, transition
    if (!fx->call_this(0x00a34f20u, seq, 6, pa)) return 1;
    wrs32(seq + 0x48, 0xFF7FFFFFu);   // -FLT_MAX, as Play leaves it
    if (ptr_ok(mgr)) wrs8(mgr + 8, (uint8_t)(rds8(mgr + 8) | 8u));
    *r = 1;
    return 1;
}

// ---- JAM's menu commands ----
// RefreshItemsList: the game's own list refresh, by the menu that is open (JIP calls 0x782a90 for the inventory, the
// container menu's Refresh for that one and the barter menu's update). With none open there is nothing to refresh.
#define FNV_INV_REFRESH 0x00782a90u   // the inventory menu's item list rebuilt (cdecl, no arguments)
#define FNV_CNT_REFRESH 0x0075c280u   // ContainerMenu::Refresh(itemForm) (thiscall)
#define FNV_BARTER_UPDATE 0x00730690u   // the barter menu's prices worked out again (cdecl, one argument)
static int c_refreshitemslist(const FMECall *c, double *r) {
    (void)c;
    *r = 1;
    if (rds32(0x011d9ea4u)) {   // InventoryMenu
        fx->call(FNV_INV_REFRESH, 0, NULL);
    } else if (rds32(0x011d93f8u)) {   // ContainerMenu
        uint32_t zero = 0;
        fx->call_this(FNV_CNT_REFRESH, rds32(0x011d93f8u), 1, &zero);
    } else if (rds32(0x011d8fa4u)) {   // BarterMenu
        uint32_t one = 1;
        fx->call(FNV_BARTER_UPDATE, 1, &one);
    }
    return 1;
}
// GetSelectedItemRef: the item the open inventory, container or barter menu has selected. Each menu's selected
// ContChangesEntry is the word after the menu's own pointer (0x11d9ea8, 0x11d93fc, 0x11d8fa8; JIP's GameUI.h), and an
// entry's form is at +8. 0 when no such menu is open or nothing is selected.
static int c_getselecteditemref(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    static const uint32_t menu[] = {0x011d9ea4u, 0x011d93f8u, 0x011d8fa4u};
    for (size_t i = 0; i < sizeof menu / sizeof menu[0]; i++) {
        if (!rds32(menu[i])) continue;
        uint32_t entry = rds32(menu[i] + 4);   // the menu's Selection()
        uint32_t item = ptr_ok(entry) ? rds32(entry + 8) : 0;
        if (ptr_ok(item)) {
            ret_fid(r, item);
            return 1;
        }
    }
    return 1;
}
// ShowQuantityMenu script maxCount [defaultCount]: the game's quantity menu, with the script called through
// fme_call_script once a count is chosen (the cancel button reports 0). The menu's own entry point is
// QuantityMenu::ShowMenu (0x7aba00: maxCount, callback, defaultCount) and its menu pointer is 0x11da618.
#define FNV_QTY_MENU 0x011da618u
#define FNV_QTY_SHOW 0x007aba00u
static uint32_t qmenu_script;   // the script the open menu reports to
static void qmenu_callback(CPU *c) {   // the menu's callback: the chosen count, through the script as a user function
    double count = (double)(int32_t)ARG(0);
    uint32_t scr = qmenu_script;
    qmenu_script = 0;
    if (scr) fme_call_script(FORM_ID(scr), &count, 1, 0);
}
static int c_showquantitymenu(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t scr = a[0].u;
    int max = (int)a[1].u, def = HAS(2) ? (int)a[2].u : max;
    static uint32_t cb;
    if (!ptr_ok(scr) || max <= 0 || rds32(FNV_QTY_MENU)) return 1;   // no script, no count, or a menu already open
    if (def < 0 || def > max) def = max;
    if (!cb) cb = rt_host_fn(qmenu_callback, "ShowQuantityMenu callback");
    if (!cb) return 1;
    qmenu_script = scr;
    uint32_t q[3] = {(uint32_t)max, cb, (uint32_t)def};
    if (fx->call(FNV_QTY_SHOW, 3, q)) *r = 1;
    else qmenu_script = 0;   // the menu did not open: nothing will call back
    return 1;
}
// HighlightBodyPartAlt bodyPart (JohnnyGuitar): highlights a body part of the calling reference in the HUD. The port
// draws no body-part highlight of its own, so the command answers 1 (accepted) and does nothing else, which is what a
// script checking the answer needs and never a crash.
static int c_highlightbodypartalt(const FMECall *c, double *r) {
    ARGS(1);
    *r = 1;
    return 1;
}

// fme_nvse_refs.c: JIP's item commands
int fme_jip_equipitemalt(const FMECall *c, double *r);
int fme_jip_unequipitemalt(const FMECall *c, double *r);
int fme_jip_dropalt(const FMECall *c, double *r);
int fme_jip_dropmealt(const FMECall *c, double *r);
int fme_jip_removemeiralt(const FMECall *c, double *r);
int fme_jip_removeitemtarget(const FMECall *c, double *r);
int fme_jip_movetocontainer(const FMECall *c, double *r);
int fme_jip_castimmediate(const FMECall *c, double *r);
int fme_jip_additemalt(const FMECall *c, double *r);

// ---- commands Functional Post Game Ending uses (behaviour read from JIP LN NVSE's and JohnnyGuitar NVSE's sources) ----
// GetNVSEVersionFull (JIP): xNVSE's version as major + minor / 10 + build / 100 (the build's low 4 bits): 6.49 for the
// 6.4.9 FME reports elsewhere (GetPluginVersion "nvse"). FME_NVSE_VERSION=0 (NVSE missing) gives 0.
static int c_nvseversionfull(const FMECall *c, double *r) {
    (void)c;
    const char *e = getenv("FME_NVSE_VERSION");
    int v = e ? atoi(e) : 6;
    *r = v == 6 ? 6.49 : v;
    return 1;
}
// GetIsLAA (JIP): 2 = LAA + 4GB patched (MacBeth runs with a full 4 GiB guest window on 64-bit arm64).
static int c_getislaa(const FMECall *c, double *r) {
    (void)c;
    *r = 2;
    return 1;
}
// IsDLLLoaded name [checkMode] (JohnnyGuitar): returns 1 for extender DLLs FME stands in for natively, 0 otherwise.
static int c_isdllloaded(const FMECall *c, double *r) {
    ARGS(2);
    *r = 0;
    const char *s = a[0].s;
    if (!s || !*s) return 1;
    const char *base = s;
    for (const char *p = s; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    char stem[128];
    snprintf(stem, sizeof stem, "%s", base);
    size_t l = strlen(stem);
    if (l >= 4 && !strcasecmp(stem + l - 4, ".dll")) stem[l - 4] = 0;
    static const char *const provided[] = {
        "nvse_1_4", "jip_nvse", "johnnyguitar", "knvse", "mcm",
        "ui_organizer", "showoffnvse", "ttw_nvse", "nvse_stewie_tweaks",
    };
    for (size_t i = 0; i < sizeof provided / sizeof provided[0]; i++)
        if (!strcasecmp(stem, provided[i])) {
            *r = 1;
            break;
        }
    if (!strcasecmp(stem, "fallout shader loader") || !strcasecmp(stem, "highreslocalmaps")) {
        fme_early_render_config_init();
        *r = !strcasecmp(stem, "highreslocalmaps") ? fme_local_map_res != 0 : fme_shader_loader;
    }
    return 1;
}
// ArchiveManager::OpenArchive (0xaf4f82): JIP LN .override BSAs prepend to the head of the archive list.
int fme_bsa_is_override(uint32_t name_va) {
    const char *name = gp(name_va);
    if (!name || !*name) return 0;
    char rel[512];
    size_t n = 0;
    for (const char *p = name; *p && n + 1 < sizeof rel; p++) rel[n++] = (*p == '\\') ? '/' : *p;
    rel[n] = 0;
    const char *s = rel;
    while (s[0] == '.' && s[1] == '/') s += 2;
    while (*s == '/') s++;
    if (!strncasecmp(s, "Data/", 5)) s += 5;
    size_t sl = strlen(s);
    if (sl < 5 || strcasecmp(s + sl - 4, ".bsa")) return 0;
    char cand[1024];
    snprintf(cand, sizeof cand, "%s/Data/%.*s.override", rt_game_dir, (int)(sl - 4), s);
    if (access(cand, F_OK) == 0) {
        rt_log("FME: .override BSA promoted to head: %s", s);
        return 1;
    }
    snprintf(cand, sizeof cand, "%s/Data/%s.override", rt_game_dir, s);
    if (access(cand, F_OK) == 0) {
        rt_log("FME: .override BSA promoted to head: %s", s);
        return 1;
    }
    return 0;
}

// ---- Phase 2 TTW commands: ShowOff, TTW NVSE, JohnnyGuitar, and core JIP LN ----

// JohnnyGuitar Extra Misc Stats (persisted in <save>.fme via fme_cosave.c)
typedef struct {
    char name[128];
    int32_t val;
} ExtraMiscStat;
static ExtraMiscStat xstats[128];
static int nxstats;
static int xstat_find(const char *name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < nxstats; i++)
        if (!strcasecmp(xstats[i].name, name)) return i;
    return -1;
}
int fme_xstat_count(void) { return nxstats; }
const char *fme_xstat_name(int i) { return (i >= 0 && i < nxstats) ? xstats[i].name : NULL; }
int32_t fme_xstat_val(int i) { return (i >= 0 && i < nxstats) ? xstats[i].val : 0; }
void fme_xstat_clear(void) { nxstats = 0; }
void fme_xstat_set(const char *name, int32_t val) {
    if (!name || !*name) return;
    int i = xstat_find(name);
    if (i < 0) {
        if (nxstats >= 128) return;
        i = nxstats++;
        snprintf(xstats[i].name, sizeof xstats[i].name, "%s", name);
    }
    xstats[i].val = val;
}
static int c_initextramiscstat(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].s && a[0].s[0] && xstat_find(a[0].s) < 0) fme_xstat_set(a[0].s, 0);
    *r = 1;
    return 1;
}
static int c_getextramiscstat(const FMECall *c, double *r) {
    ARGS(1);
    int i = xstat_find(a[0].s);
    *r = i >= 0 ? (double)xstats[i].val : 0;
    return 1;
}
static int c_modextramiscstat(const FMECall *c, double *r) {
    ARGS(2);
    if (!a[0].s || !a[0].s[0]) return 1;
    int i = xstat_find(a[0].s);
    int32_t cur = i >= 0 ? xstats[i].val : 0;
    int32_t nv = cur + (int32_t)a[1].u;
    fme_xstat_set(a[0].s, nv);
    *r = (double)nv;
    return 1;
}
// GetQuestFailed quest (JohnnyGuitar): TESQuest::questFlags (+0x3c) bit 0x40 (kFailed)
static int c_getquestfailed(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t q = a[0].u;
    *r = (q && rds8(q + 4) == 71 && (rds8(q + 0x3c) & 0x40)) ? 1 : 0;
    return 1;
}
// GetActorHasBaseFlag bit [actorBase] (ShowOff NVSE): TESActorBaseData::flags (+4) bit test
static int c_getactorhasbaseflag(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t bit = a[0].u;
    uint32_t f = (HAS(1) && a[1].u) ? a[1].u : (c->this_obj ? rds32(c->this_obj + 0x20) : 0);
    uint32_t bd = (f && bit < 32) ? fme_component(f, "TESActorBaseData") : 0;
    *r = bd ? (double)((rds32(bd + 4) >> bit) & 1u) : 0;
    return 1;
}
// TTW_ShowGeneProjector (TTW NVSE, opcode 0x3800): opens RaceSexMenu in chargen mode (0x705870(1))
static int c_ttw_showgeneprojector(const FMECall *c, double *r) {
    (void)c;
    if (player()) {
        uint32_t mode = 1;
        fx->call(0x00705870u, 1, &mode);
    }
    *r = 1;
    return 1;
}
// TTW_GetPlugins (TTW NVSE): returns NVSE array of [modName, headerVersion] for every loaded plugin
static int c_ttw_getplugins(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t dh = rds32(0x011c3f2cu), n = dh ? rds32(dh + 0x218) : 0;
    for (uint32_t i = 0; i < n && i < 255; i++) {
        uint32_t tf = rds32(dh + 0x21c + 4u * i);
        if (!tf) continue;
        uint32_t sub = fme_arr_new(ARR_ARRAY, mod2(c));
        Val vn = {.type = V_STR, .s = (char *)gp(tf + 0x20)};
        Val vv = {.type = V_NUM, .n = (double)rdsf(tf + 0x3dc)};
        fme_arr_push(sub, &vn);
        fme_arr_push(sub, &vv);
        Val vs = {.type = V_ARR, .arr = sub};
        fme_arr_push(id, &vs);
    }
    return 1;
}
// TTW_EnableRadioFix enable (TTW NVSE): toggles Capital Wasteland radio fix state
static int ttw_radio_fix;
static int c_ttw_enableradiofix(const FMECall *c, double *r) {
    ARGS(1);
    ttw_radio_fix = a[0].u != 0;
    *r = ttw_radio_fix;
    return 1;
}
// GetActorValueModifier av [filter=3] (JIP): bit 1 permanent (vtable +0x18), bit 2 temporary (vtable +0x10)
static int c_getavmod(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ref = c->this_obj;
    if (!ref || (rds8(ref + 4) != 59 && rds8(ref + 4) != 60)) return 1;
    uint32_t av = a[0].u;
    int filt = HAS(1) ? (int)a[1].u : 3;
    uint32_t owner = ref + 0xa4u, vt = rds32(owner);
    if (!vt) return 1;
    double sum = 0;
    if (filt & 1) {
        fx->call_this(rds32(vt + 0x18), owner, 1, &av);
        sum += fpop(c);
    }
    if (filt & 2) {
        fx->call_this(rds32(vt + 0x10), owner, 1, &av);
        sum += fpop(c);
    }
    *r = sum;
    return 1;
}
// GetFormFromMod modName hexID (JIP): resolves a form by plugin filename and hex local form ID
static int c_getformfrommod(const FMECall *c, double *r) {
    ARGS(2);
    if (!a[0].s || !a[1].s) return 1;
    uint32_t dh = rds32(0x011c3f2cu), n = dh ? rds32(dh + 0x218) : 0;
    for (uint32_t i = 0; i < n && i < 255; i++) {
        uint32_t tf = rds32(dh + 0x21c + 4u * i);
        const char *nm = tf ? (const char *)gp(tf + 0x20) : NULL;
        if (nm && !strcasecmp(nm, a[0].s)) {
            uint32_t raw = (uint32_t)strtoul(a[1].s, NULL, 16);
            ret_id(r, fx->lookup_form((i << 24) | (raw & 0x00ffffffu)));
            return 1;
        }
    }
    return 1;
}
// GetKiller (JIP): Actor::killer (+0xc0)
static int c_getkiller(const FMECall *c, double *r) {
    uint32_t ref = c->this_obj;
    if (ref && (rds8(ref + 4) == 59 || rds8(ref + 4) == 60)) ret_id(r, rds32(ref + 0xc0u));
    return 1;
}
// GetCurrentAmmo (JIP): reference-version of GetPlayerCurrentAmmo
static int c_getcurrentammo(const FMECall *c, double *r) {
    uint32_t actor = c->this_obj;
    uint32_t w = actor ? fme_equipped_object(actor, 5) : 0;
    ret_id(r, w ? fx->call_this(FNV_WEAP_AMMO, w, 1, &actor) : 0);
    return 1;
}
// GetCreatureType [actorBase] (JIP): TESCreature::type (+0x12c), -1 if not a creature
static int c_getcreaturetype(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = (HAS(0) && a[0].u) ? a[0].u : (c->this_obj ? rds32(c->this_obj + 0x20) : 0);
    *r = (f && rds8(f + 4) == 43) ? (double)rds8(f + 0x12cu) : -1.0;
    return 1;
}
// GetCellImageSpace cell (JIP): TESObjectCELL ExtraDataList (+0x28), ExtraCellImageSpace (0x59) -> +0xc
static int c_getcellimagespace(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t cell = a[0].u;
    if (cell && rds8(cell + 4) == 57) {
        uint32_t t = 0x59u, x = fx->call_this(0x00410220u, cell + 0x28u, 1, &t);
        ret_id(r, x ? rds32(x + 0x0cu) : 0);
    }
    return 1;
}
// GetPerkFlag perk flag (JIP): 0 isTrait (+0x38), 1 isPlayable (+0x3b), 2 isHidden (+0x3c)
static int c_getperkflag(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t perk = a[0].u, flag = a[1].u;
    if (!perk || rds8(perk + 4) != 86) return 1;
    if (flag == 0) *r = rds8(perk + 0x38u) != 0;
    else if (flag == 1) *r = rds8(perk + 0x3bu) != 0;
    else if (flag == 2) *r = rds8(perk + 0x3cu) != 0;
    return 1;
}
// GetPerkEntryCount perk (JIP): count of BGSPerk::entries (+0x48)
static int c_getperkentrycount(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t perk = a[0].u, cnt = 0;
    if (perk && rds8(perk + 4) == 86) {
        for (uint32_t node = perk + 0x48u; node; node = rds32(node + 4))
            if (rds32(node)) cnt++;
    }
    *r = cnt;
    return 1;
}
// GetNthPerkEntryType perk idx (JIP): 6 Quest, 5 Ability, 1..4 EntryPointFunctionData subclass
static int c_getnthperkentrytype(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = perk_entry(a[0].u, (int)a[1].u);
    if (!e) return 1;
    uint32_t vt = rds32(e);
    if (vt == 0x01046b84u) *r = 6;
    else if (vt == 0x01046c44u) *r = 5;
    else if (vt == 0x01046d0cu) {
        uint32_t d = rds32(e + 0xc), dvt = d ? rds32(d) : 0;
        if (dvt == 0x010462c0u) *r = 1;
        else if (dvt == 0x01046300u) *r = 2;
        else if (dvt == 0x01046320u) *r = 3;
        else if (dvt == 0x01046340u) *r = 4;
    }
    return 1;
}
// GetPlayerPerks (JIP): PlayerCharacter::perkRanksPC (+0x87c)
static int c_getplayerperks(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t p = player();
    if (!p) return 1;
    for (uint32_t node = p + 0x87cu; node; node = rds32(node + 4)) {
        uint32_t pr = rds32(node), perk = pr ? rds32(pr) : 0;
        if (perk) {
            Val v = {.type = V_FORM, .form = rds32(perk + 0xc)};
            fme_arr_push(id, &v);
        }
    }
    return 1;
}
// GetLoadedTypeArray typeID [modIdx=-1] (JIP): walks allFormsMap (0x011c54c0)
static int c_getloadedtypearray(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t want = a[0].u;
    int mod_filter = HAS(1) ? (int)a[1].u : -1;
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t map = rds32(0x011c54c0u);
    if (!map) return 1;
    uint32_t nb = rds32(map + 4), buckets = rds32(map + 8);
    if (!buckets || nb > (1u << 20)) return 1;
    for (uint32_t i = 0; i < nb; i++) {
        for (uint32_t ent = rds32(buckets + 4u * i); ent; ent = rds32(ent)) {
            uint32_t form = rds32(ent + 8);
            if (!form || rds8(form + 4) != want) continue;
            uint32_t fid = rds32(form + 0xc);
            if (mod_filter >= 0 && (int)(fid >> 24) != mod_filter) continue;
            Val v = {.type = V_FORM, .form = fid};
            fme_arr_push(id, &v);
        }
    }
    return 1;
}
// GetTeammates (JIP): PlayerCharacter::teammates (+0x5fc)
static int c_getteammates(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t p = player();
    if (!p) return 1;
    for (uint32_t node = p + 0x5fcu; node; node = rds32(node + 4)) {
        uint32_t tm = rds32(node);
        if (tm) {
            Val v = {.type = V_FORM, .form = rds32(tm + 0xc)};
            fme_arr_push(id, &v);
        }
    }
    return 1;
}
// GetDestructionDataNumStages form (JIP): BGSDestructibleObjectForm::data (+4) -> stageCount (+4)
static int c_getdestrnumstages(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u;
    if (f && rds8(f + 4) >= 58 && rds8(f + 4) <= 64) f = rds32(f + 0x20);
    uint32_t d = f ? fme_component(f, "BGSDestructibleObjectForm") : 0;
    uint32_t data = d ? rds32(d + 4) : 0;
    *r = data ? (double)rds8(data + 4) : 0;
    return 1;
}
// SetObjectEffect item effect (JIP): TESEnchantableForm::enchantItem (+4)
static int c_setobjecteffect(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[0].u;
    if (f && rds8(f + 4) >= 58 && rds8(f + 4) <= 64) f = rds32(f + 0x20);
    uint32_t ench = f ? fme_component(f, "TESEnchantableForm") : 0;
    if (ench) {
        wrs32(ench + 4, a[1].u);
        *r = 1;
    }
    return 1;
}
// SetExplosionTraitForm explosion traitID newForm (JIP): traits 0..6 on BGSExplosion
static int c_setexplosiontraitform(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t ex = a[0].u, trait = a[1].u;
    if (!ex || rds8(ex + 4) != 81 || trait > 6) return 1;
    static const uint32_t offs[7] = {0x80, 0x84, 0x94, 0x90, 0x70, 0x58, 0x6c};
    wrs32(ex + offs[trait], a[2].u);
    *r = 1;
    return 1;
}
// DisableNavMeshAlt / EnableNavMeshAlt navmesh (JIP): NavMesh singleton (0x6c0720) -> 0x6c1150 / 0x6c1130
static int navmesh_alt(const FMECall *c, double *r, int disable) {
    ARGS(1);
    uint32_t f = a[0].u;
    if (!f) return 1;
    uint32_t id = rds32(f + 0xc);
    uint32_t mgr = fx->call(0x006c0720u, 0, NULL);
    if (mgr) fx->call_this(disable ? 0x006c1150u : 0x006c1130u, mgr, 1, &id);
    *r = 1;
    return 1;
}
static int c_disablenavmeshalt(const FMECall *c, double *r) { return navmesh_alt(c, r, 1); }
static int c_enablenavmeshalt(const FMECall *c, double *r) { return navmesh_alt(c, r, 0); }
// GetItemRefCurrentHealth [baseHealth] (JIP): ExtraHealth (0x25, float +0xc), or base TESHealthForm (+4)
static int c_getitemrefhealth(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ref = c->this_obj;
    if (!ref) return 1;
    uint32_t t = 0x25u, x = fx->call_this(0x00410220u, ref + 0x44u, 1, &t);
    if (x) {
        *r = (double)rdsf(x + 0x0cu);
        return 1;
    }
    uint32_t base = rds32(ref + 0x20), hf = base ? fme_component(base, "TESHealthForm") : 0;
    *r = hf ? (double)rds32(hf + 4) : 0;
    return 1;
}
// MoveToEditorPosition [resetTransform] (JIP): ExtraStartingPosition (0x0f) + ExtraStartingWorldOrCell (0x49)
static int c_movetoeditorpos(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ref = c->this_obj;
    if (!ref) return 1;
    uint32_t t_pos = 0x0fu, xpos = fx->call_this(0x00410220u, ref + 0x44u, 1, &t_pos);
    if (!xpos) return 1;
    uint32_t t_wc = 0x49u, xwc = fx->call_this(0x00410220u, ref + 0x44u, 1, &t_wc);
    uint32_t wc = xwc ? rds32(xwc + 0x0cu) : 0, cell = 0, world = 0;
    if (wc && rds8(wc + 4) == 57) {
        cell = wc;
        world = rds32(cell + 0xc0u);
    } else if (wc && rds8(wc + 4) == 65) {
        world = wc;
        cell = rds32(world + 0x38u);
    } else {
        cell = rds32(ref + 0x40u);
        world = cell ? rds32(cell + 0xc0u) : 0;
    }
    uint32_t pos_va = xpos + 0x0cu;
    uint32_t rot_z = rds32(xpos + 0x20u);
    fx->call_this(0x00575830u, ref, 1, &pos_va);
    fx->call_this(0x005757d0u, ref, 1, &rot_z);
    if (cell != rds32(ref + 0x40u) || (cell == 0 && world != 0)) {
        uint32_t ma[3] = {ref, cell, world};
        fx->call(0x00573800u, 3, ma);
    }
    *r = 1;
    return 1;
}
// the game's time globals (GameTimeGlobals at 0x11de7b8: TESGlobal* year, month (0-based), day, hour, days passed);
// a TESGlobal's value is the float at +0x24
#define FNV_TIME_GLOBALS 0x011de7b8u
static uint32_t time_global(int i) {
    return rds32(FNV_TIME_GLOBALS + 4u * (uint32_t)i);
}
static float time_value(int i) {
    uint32_t g = time_global(i);
    return g ? rdsf(g + 0x24) : 0;
}
// GetGameDaysPassed [year month day] (JIP): days from that date (month 1-based; default 13 Oct 2281) to the game's
// date, plus the hour as a fraction of a day. No leap years. JIP's own quirks kept: a month above 12 gives 0, and a
// start later in the same year (or in a later year) counts only the difference of the days.
static int c_gamedayspassed(const FMECall *c, double *r) {
    ARGS(3);
    static const int dpm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int y = HAS(0) ? (int)a[0].u : 2281, m = HAS(1) ? (int)a[1].u : 10, d = HAS(2) ? (int)a[2].u : 13;
    if (m < 1 || m > 12) return 1;
    m--;
    int cy = (int)time_value(0), cm = (int)time_value(1), cd = (int)time_value(2), days;
    if (cm < 0 || cm > 11) return 1;
    int dy = cy - y;
    if (dy > 0) {
        days = dpm[m] - d;
        for (int i = m + 1; i < 12; i++)
            days += dpm[i];
        days += 365 * (dy - 1);
        for (int i = 0; i < cm; i++)
            days += dpm[i];
        days += cd - 1;
    } else if (dy == 0 && m < cm) {
        days = dpm[m] - d;
        for (int i = m + 1; i < cm; i++)
            days += dpm[i];
        days += cd - 1;
    } else
        days = cd - d;
    *r = (float)days + time_value(3) / 24.0f;
    return 1;
}
// SetGameHour hour (JIP): the GameHour global; an hour earlier than the current one means that hour tomorrow (24 +
// hour). Hours past 24 are left for the game's own clock to turn into days (TimeGlobals' update, 0x867a40).
static int c_setgamehour(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t g = time_global(3);
    float h = a[0].f;
    if (!g || h < 0) return 1;
    if (h < rdsf(g + 0x24)) h += 24;
    wrsf(g + 0x24, h);
    return 1;
}
// the loaded files: TESDataHandler's file list (+0x21c, count at +0x218); TESFile: its name at +0x20, its load index
// at +0x40c. A form's files: TESForm's list at +0x10 (item, next), the defining file first, the winning one last.
static uint32_t loaded_file(int i) {
    uint32_t d = rds32(0x011c3f2cu);
    return d && i >= 0 && i < 255 && i < (int)rds32(d + 0x218) ? rds32(d + 0x21c + 4u * (uint32_t)i) : 0;
}
static int form_last_file(uint32_t f) {   // the load index of the last file that has the form, 255 when none
    int idx = 255;
    for (uint32_t n = f ? f + 0x10 : 0; n; n = rds32(n + 4)) {
        uint32_t file = rds32(n);
        if (file) idx = rds8(file + 0x40c);
    }
    return idx;
}
// GetModName index [keep extension] (JIP): the loaded file's name, without its extension unless asked; "" when there
// is none
static int c_getmodname(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = loaded_file((int)a[0].u);
    char name[300] = "";
    if (f) {
        snprintf(name, sizeof name, "%s", (const char *)gp(f + 0x20));
        char *dot = strchr(name, '.');
        if (dot && !(HAS(1) && a[1].u)) *dot = 0;
    }
    *r = fme_str_new(name, mod_of(c));
    return 1;
}
// IsFormOverridden form (JIP): the last file that has the form is loaded after the calling script's own file
static int c_isformoverridden(const FMECall *c, double *r) {
    ARGS(1);
    int last = form_last_file(a[0].u);
    *r = last != 255 && last > mod_of(c);
    return 1;
}
// GetFormOverrideIndex form (JohnnyGuitar): the load index of the last file that has the form (the defining file's
// when nothing overrides it), 255 for a form no file has
static int c_formoverrideindex(const FMECall *c, double *r) {
    ARGS(1);
    *r = form_last_file(a[0].u);
    return 1;
}
// SetFullNameAlt name [base] (JIP; SetActorFullNameAlt): the name of an NPC, creature, talking activator or cell (the
// calling reference's base when none is given), marked changed (TESForm::MarkAsModified, virtual 0x48: 0x20 for an
// actor base's name, 4 for the others) so the save keeps it.
#define FNV_SET_FULLNAME_ALT 0x00489100u   // TESFullName::SetFullName(const char *) (thiscall)
static int c_setfullnamealt(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[1].u;
    if (!f && c->this_obj) f = rds32(c->this_obj + 0x20);
    int t = f ? rds8(f + 4) : 0;
    if (t != 42 && t != 43 && t != 22 && t != 57) return 1;   // NPC_, CREA, TACT, CELL
    uint32_t fn = fme_component(f, "TESFullName");
    if (!fn) return 1;
    uint32_t g = gstrdup(a[0].s), flag = t == 42 || t == 43 ? 0x20 : 4;
    fx->call_this(FNV_SET_FULLNAME_ALT, fn, 1, &g);
    gfree(g);
    fx->call_this(rds32(rds32(f) + 0x48), f, 1, &flag);
    return 1;
}
// MessageBoxExAlt callback format args... (JIP): MessageBoxEx's box ("message|button|button..."), whose pressed
// button (0-based) is passed to the callback script or lambda instead of being read with GetButtonPressed. A leading
// "^title^" is the box's title: shown here as the message's first line. The callbacks wait, last in first out (as in
// JIP, at most 15), for the interface's pressed-button byte (InterfaceManager +0xe4, 0xff when none), checked each frame.
void fme_message_box(const char *text);
static uint32_t msgbox_cb[15];
static int nmsgbox_cb;
static int c_messageboxexalt(const FMECall *c, double *r) {
    ARGS(22);
    int given = 2;
    while (given < 22 && HAS(given))
        given++;
    char text[2048], box[2100];
    fme_format(text, sizeof text, a[1].s, a + 2, given - 2);
    const char *msg = text;
    char *end;
    if (text[0] == '^' && (end = strchr(text + 1, '^'))) {
        *end = 0;
        snprintf(box, sizeof box, "%s\n%s", text + 1, end + 1);
        msg = box;
    }
    if (nmsgbox_cb >= 15) return 1;
    uint32_t s = a[0].u && rds8(a[0].u + 4) == 17 ? a[0].u : 0;   // a Script (form type 17), else no callback
    uint32_t im = rds32(FNV_INTERFACE);
    if (im) wrs8(im + 0xe4, 0xff);
    msgbox_cb[nmsgbox_cb++] = s;
    fme_message_box(msg);
    return 1;
}
static void msgbox_frame(void) {
    uint32_t im = nmsgbox_cb ? rds32(FNV_INTERFACE) : 0;
    if (!im) return;
    uint8_t b = rds8(im + 0xe4);
    if (b == 0xff) return;
    wrs8(im + 0xe4, 0xff);
    uint32_t s = msgbox_cb[--nmsgbox_cb];
    fx->log("MessageBoxExAlt: button %d, callback %08X", b, s ? FORM_ID(s) : 0);
    if (s) {
        double arg = b;
        fme_call_script(FORM_ID(s), &arg, 1, 0);
    }
}

// ---- Tale of Two Wastelands (Phase 2B: 13 JIP LN utilities) ----
// IsAnimPlayingEx category [subType] [flags] [unused]
// Classification table {category, subType, flags} for FNV animation group IDs 0..244.
static const uint8_t anim_cls[245][3] = {
    {1, 1, 0},  {1, 1, 0},  {1, 1, 0},  {2, 1, 0},  {2, 2, 0},  {2, 3, 0},  {2, 4, 0},  {2, 1, 1},  {2, 2, 1},
    {2, 3, 1},  {2, 4, 1},  {2, 1, 2},  {2, 2, 2},  {2, 3, 2},  {2, 4, 2},  {2, 3, 4},  {2, 4, 4},  {3, 0, 0},
    {3, 0, 1},  {3, 0, 2},  {3, 0, 4},  {3, 0, 5},  {3, 0, 6},  {1, 2, 0},  {1, 2, 0},  {1, 2, 0},  {3, 1, 0},
    {3, 1, 1},  {3, 1, 2},  {3, 1, 4},  {3, 1, 5},  {3, 1, 6},  {3, 2, 0},  {3, 2, 1},  {3, 2, 2},  {3, 2, 4},
    {3, 2, 5},  {3, 2, 6},  {3, 3, 0},  {3, 3, 1},  {3, 3, 2},  {3, 3, 4},  {3, 3, 5},  {3, 3, 6},  {3, 4, 0},
    {3, 4, 1},  {3, 4, 2},  {3, 4, 4},  {3, 4, 5},  {3, 4, 6},  {3, 5, 0},  {3, 5, 1},  {3, 5, 2},  {3, 5, 4},
    {3, 5, 5},  {3, 5, 6},  {3, 6, 0},  {3, 6, 1},  {3, 6, 2},  {3, 6, 4},  {3, 6, 5},  {3, 6, 6},  {3, 7, 0},
    {3, 7, 1},  {3, 7, 2},  {3, 7, 4},  {3, 7, 5},  {3, 7, 6},  {3, 8, 0},  {3, 8, 1},  {3, 8, 2},  {3, 8, 4},
    {3, 8, 5},  {3, 8, 6},  {3, 10, 0}, {3, 10, 1}, {3, 10, 2}, {3, 10, 4}, {3, 10, 5}, {3, 10, 6}, {3, 11, 0},
    {3, 11, 1}, {3, 11, 2}, {3, 11, 4}, {3, 11, 5}, {3, 11, 6}, {3, 12, 0}, {3, 12, 1}, {3, 12, 2}, {3, 12, 4},
    {3, 12, 5}, {3, 12, 6}, {3, 23, 0}, {3, 23, 0}, {3, 23, 0}, {3, 23, 0}, {3, 23, 0}, {3, 23, 0}, {3, 23, 0},
    {3, 23, 0}, {3, 23, 0}, {3, 23, 0}, {3, 21, 0}, {3, 21, 1}, {3, 21, 2}, {3, 21, 4}, {3, 21, 5}, {3, 21, 6},
    {3, 22, 0}, {3, 22, 1}, {3, 22, 2}, {3, 22, 4}, {3, 22, 5}, {3, 22, 6}, {3, 13, 0}, {3, 13, 1}, {3, 13, 2},
    {3, 13, 4}, {3, 13, 5}, {3, 13, 6}, {3, 14, 0}, {3, 14, 1}, {3, 14, 2}, {3, 14, 4}, {3, 14, 5}, {3, 14, 6},
    {3, 15, 0}, {3, 15, 1}, {3, 15, 2}, {3, 15, 4}, {3, 15, 5}, {3, 15, 6}, {3, 16, 0}, {3, 16, 1}, {3, 16, 2},
    {3, 16, 4}, {3, 16, 5}, {3, 16, 6}, {3, 17, 0}, {3, 17, 1}, {3, 17, 2}, {3, 17, 4}, {3, 17, 5}, {3, 17, 6},
    {3, 9, 0},  {3, 9, 1},  {3, 9, 2},  {3, 9, 4},  {3, 9, 5},  {3, 9, 6},  {3, 18, 0}, {3, 18, 1}, {3, 18, 2},
    {3, 18, 4}, {3, 18, 5}, {3, 18, 6}, {3, 19, 0}, {3, 19, 1}, {3, 19, 2}, {3, 19, 4}, {3, 19, 5}, {3, 19, 6},
    {3, 20, 0}, {3, 20, 1}, {3, 20, 2}, {3, 20, 4}, {3, 20, 5}, {3, 20, 6}, {1, 0, 0},  {1, 0, 0},  {1, 3, 0},
    {1, 3, 0},  {1, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},
    {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},
    {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},  {4, 0, 0},
    {4, 0, 0},  {4, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},
    {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},
    {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {5, 0, 0},  {1, 0, 0},  {1, 0, 0},
    {1, 0, 0},  {1, 0, 0},  {2, 5, 0},  {2, 5, 0},  {2, 5, 0},  {1, 4, 0},  {1, 4, 0},  {1, 4, 0},  {1, 4, 0},
    {1, 4, 0},  {1, 4, 0},  {2, 5, 0},  {2, 5, 0},  {2, 5, 0},  {2, 5, 0},  {1, 0, 0},  {2, 5, 0},  {2, 5, 0},
    {2, 5, 0},  {2, 5, 0},
};
static int c_isanimplayingex(const FMECall *c, double *r) {
    ARGS(4);
    uint32_t ref = c->this_obj;
    if (!is_actor(ref)) return 1;
    uint32_t cat = a[0].u, sub = HAS(1) ? a[1].u : 0, fl = HAS(2) ? a[2].u : 0;
    uint32_t ad = fx->call_this(rds32(rds32(ref) + 0x1e4u), ref, 0, NULL);
    if (ad < 0x10000u) return 1;
    for (int i = 0; i < 8; i++) {
        uint32_t gid = rds16(ad + 0x4cu + (uint32_t)i * 2u) & 0xffu;
        if (gid >= 245) continue;
        if (anim_cls[gid][0] != cat) continue;
        if (cat < 4 && sub && anim_cls[gid][1] != sub) continue;
        if (fl && !(anim_cls[gid][2] & fl)) continue;
        *r = 1;
        return 1;
    }
    return 1;
}

// IsMusicPlaying [mediaSet] / SetMusicState state: PlayingMusic singleton at 0x011dd0f0
static int fme_music_paused;
static int c_setmusicstate(const FMECall *c, double *r) {
    ARGS(1);
    int st = a[0].u != 0;
    fme_music_paused = st;
    wrs8(0x011dd0f0u + 0x222u, (uint8_t)st);
    *r = 1;
    return 1;
}
static int c_ismusicplaying(const FMECall *c, double *r) {
    ARGS(1);
    if (rds8(0x011dd0f0u + 0x222u) != 0 || fme_music_paused) {
        *r = 1;
        return 1;
    }
    uint8_t flags = rds8(0x011dd0f0u + 0x220u) | rds8(0x011dd0f0u + 0x221u);
    *r = (flags & 0x10u) ? 2 : 0;
    return 1;
}

// ToggleCraftingMessages [enable]: suppresses RecipeMenu's QueueUIMessage at 0x7289e5 via fme_mute_ui
int fme_crafting_msgs = 1;
static _Thread_local int craft_msg_muted;
void fme_craft_msg_begin(void) {
    extern int fme_mute_ui;
    craft_msg_muted = 0;
    if (!fme_crafting_msgs) {
        fme_mute_ui++;
        craft_msg_muted = 1;
    }
}
void fme_craft_msg_end(void) {
    extern int fme_mute_ui;
    if (craft_msg_muted) {
        if (fme_mute_ui > 0) fme_mute_ui--;
        craft_msg_muted = 0;
    }
}
static int c_togglecraftingmessages(const FMECall *c, double *r) {
    ARGS(1);
    if (HAS(0)) fme_crafting_msgs = a[0].u != 0;
    *r = fme_crafting_msgs;
    return 1;
}

// MarkActivatorAshPile activator / AttachAshPileEx activator
static uint32_t ash_piles[32];
static int n_ash_piles;
int fme_is_ash_pile(uint32_t form_id) {
    for (int i = 0; i < n_ash_piles; i++)
        if (ash_piles[i] == form_id) return 1;
    return 0;
}
static int c_markactivatorashpile(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u < 0x10000u) return 1;
    uint32_t id = FORM_ID(a[0].u);
    if (!fme_is_ash_pile(id) && n_ash_piles < 32) ash_piles[n_ash_piles++] = id;
    *r = 1;
    return 1;
}
static int c_attachashpileex(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u < 0x10000u || c->this_obj < 0x10000u) return 1;
    uint32_t scratch = fx->alloc(32);
    if (!scratch) return 1;
    memset(gp(scratch), 0, 32);
    uint32_t prev = rds32(0x011ca280u);
    wrs32(0x011ca280u, a[0].u);
    uint32_t args[8] = {0, scratch, c->this_obj, c->containing_obj, c->script, c->locals, scratch + 8, scratch + 16};
    fx->call(0x005db870u, 8, args);
    wrs32(0x011ca280u, prev);
    fx->free(scratch);
    *r = 1;
    return 1;
}

// SetTerminalUIModel terminalOrList [nifPath]: swaps [0x11a0bb0] at 0x7fef1e based on ComputersMenu target
static struct {
    uint32_t id;
    char path[260];
    uint32_t guest_str;
} term_models[128];
static int n_term_models;
static void term_model_set_one(uint32_t id, const char *path) {
    int idx = -1;
    for (int i = 0; i < n_term_models; i++)
        if (term_models[i].id == id) {
            idx = i;
            break;
        }
    if (!path || !path[0]) {
        if (idx >= 0) {
            if (term_models[idx].guest_str) fx->free(term_models[idx].guest_str);
            term_models[idx] = term_models[--n_term_models];
        }
        return;
    }
    if (idx < 0) {
        if (n_term_models >= 128) return;
        idx = n_term_models++;
        memset(&term_models[idx], 0, sizeof term_models[idx]);
        term_models[idx].id = id;
    }
    snprintf(term_models[idx].path, sizeof term_models[idx].path, "%s", path);
    if (term_models[idx].guest_str) fx->free(term_models[idx].guest_str);
    size_t len = strlen(term_models[idx].path) + 1;
    uint32_t g = fx->alloc((uint32_t)len);
    if (g) memcpy(gp(g), term_models[idx].path, len);
    term_models[idx].guest_str = g;
}
static int c_setterminalmodel(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u < 0x10000u) return 1;
    const char *path = HAS(1) ? a[1].s : "";
    if (rds8(a[0].u + 4) == 85) {
        for (uint32_t m = a[0].u + 0x18u; m; m = rds32(m + 4)) {
            uint32_t item = rds32(m);
            if (item >= 0x10000u) term_model_set_one(FORM_ID(item), path);
        }
    } else {
        term_model_set_one(FORM_ID(a[0].u), path);
    }
    *r = 1;
    return 1;
}
void fme_terminal_model_hook(void) {
    static uint32_t orig_term_nif;
    if (!orig_term_nif) orig_term_nif = rds32(0x011a0bb0u);
    uint32_t desired = orig_term_nif;
    uint32_t cm = rds32(0x011d9334u);
    if (cm >= 0x10000u && n_term_models > 0) {
        uint32_t tref = rds32(cm + 0xacu);
        uint32_t tbase = rds32(cm + 0xa8u);
        if (tbase < 0x10000u && tref >= 0x10000u) tbase = rds32(tref + 0x20u);
        uint32_t ref_id = tref >= 0x10000u ? FORM_ID(tref) : 0;
        uint32_t base_id = tbase >= 0x10000u ? FORM_ID(tbase) : 0;
        for (int i = 0; i < n_term_models; i++) {
            if ((ref_id && term_models[i].id == ref_id) || (base_id && term_models[i].id == base_id)) {
                if (term_models[i].guest_str) desired = term_models[i].guest_str;
                break;
            }
        }
    }
    if (desired && rds32(0x011a0bb0u) != desired) {
        wrs32(0x011a0bb0u, desired);
        fx->call(0x007ffe00u, 0, NULL);
    }
}

// PushObject x y z force [originRef]: applies Havok linear velocity to target's bhkWorldObject
static int c_pushobject(const FMECall *c, double *r) {
    ARGS(5);
    uint32_t ref = c->this_obj;
    if (ref < 0x10000u) return 1;
    uint32_t orig = (HAS(4) && a[4].u >= 0x10000u) ? a[4].u : ref;
    float ox = rdsf(orig + 0x30u) + a[0].f;
    float oy = rdsf(orig + 0x34u) + a[1].f;
    float oz = rdsf(orig + 0x38u) + a[2].f;
    float dx = rdsf(ref + 0x30u) - ox;
    float dy = rdsf(ref + 0x34u) - oy;
    float dz = rdsf(ref + 0x38u) - oz;
    float len = sqrtf(dx * dx + dy * dy + dz * dz);
    float force = a[3].f * 0.0142875f;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    if (len > 1e-4f) {
        float s = force / len;
        vx = dx * s;
        vy = dy * s;
        vz = dz * s;
    } else if (a[0].f != 0.0f || a[1].f != 0.0f || a[2].f != 0.0f) {
        float alen = sqrtf(a[0].f * a[0].f + a[1].f * a[1].f + a[2].f * a[2].f);
        float s = force / alen;
        vx = a[0].f * s;
        vy = a[1].f * s;
        vz = a[2].f * s;
    }
    uint32_t st = rds32(ref + 0x64u);
    uint32_t root = st >= 0x10000u ? rds32(st + 0x14u) : 0;
    uint32_t col = root >= 0x10000u ? rds32(root + 0x1cu) : 0;
    uint32_t body = col >= 0x10000u ? rds32(col + 0x10u) : 0;
    if (body >= 0x10000u) {
        uint32_t raw = fx->alloc(32);
        if (raw) {
            uint32_t vec = (raw + 15u) & ~15u;
            wrsf(vec + 0u, vx);
            wrsf(vec + 4u, vy);
            wrsf(vec + 8u, vz);
            wrsf(vec + 12u, 0.0f);
            fx->call_this(0x00561690u, body, 1, &vec);
            fx->free(raw);
        }
    }
    *r = 1;
    return 1;
}

// Per-load utility sets: combat disabled, interaction disabled, script waits, non-cannibalizable corpses
static uint32_t no_combat_refs[64];
static int n_no_combat;
static uint32_t no_interact_ids[64];
static int n_no_interact;
static struct {
    uint32_t script, locals;
    int rem;
} script_waits[32];
static int n_script_waits;
static uint32_t no_cannibal_refs[64];
static int n_no_cannibal;

static void idset_update(uint32_t *arr, int *n, int cap, uint32_t id, int add) {
    int at = -1;
    for (int i = 0; i < *n; i++)
        if (arr[i] == id) {
            at = i;
            break;
        }
    if (add) {
        if (at < 0 && *n < cap) arr[(*n)++] = id;
    } else if (at >= 0) {
        arr[at] = arr[--(*n)];
    }
}
static int idset_has(const uint32_t *arr, int n, uint32_t id) {
    for (int i = 0; i < n; i++)
        if (arr[i] == id) return 1;
    return 0;
}
static void fme_ttw_util_reset(void) {
    n_no_combat = 0;
    n_no_interact = 0;
    n_script_waits = 0;
    n_no_cannibal = 0;
    fme_music_paused = 0;
}
static int c_getcombatdisabled(const FMECall *c, double *r) {
    if (c->this_obj >= 0x10000u && idset_has(no_combat_refs, n_no_combat, FORM_ID(c->this_obj))) *r = 1;
    return 1;
}
static int c_setcombatdisabled(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t target = (HAS(1) && a[1].u >= 0x10000u) ? a[1].u : c->this_obj;
    if (target >= 0x10000u) idset_update(no_combat_refs, &n_no_combat, 64, FORM_ID(target), a[0].u != 0);
    *r = 1;
    return 1;
}
static int c_setinteractiondisabled(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t target = (HAS(1) && a[1].u >= 0x10000u) ? a[1].u : c->this_obj;
    if (target >= 0x10000u) idset_update(no_interact_ids, &n_no_interact, 64, FORM_ID(target), a[0].u != 0);
    *r = 1;
    return 1;
}
static int c_scriptwait(const FMECall *c, double *r) {
    ARGS(1);
    int count = (int)a[0].u;
    int at = -1;
    for (int i = 0; i < n_script_waits; i++)
        if (script_waits[i].script == c->script && script_waits[i].locals == c->locals) {
            at = i;
            break;
        }
    if (at >= 0) {
        if (--script_waits[at].rem <= 0) script_waits[at] = script_waits[--n_script_waits];
    } else if (count > 0 && n_script_waits < 32) {
        script_waits[n_script_waits++] = (typeof(script_waits[0])){c->script, c->locals, count};
    }
    *r = 1;
    return 1;
}
static int c_donnerreedkuruparty(const FMECall *c, double *r) {
    ARGS(1);
    if (c->this_obj >= 0x10000u) idset_update(no_cannibal_refs, &n_no_cannibal, 64, FORM_ID(c->this_obj), a[0].u != 0);
    *r = 1;
    return 1;
}

// ---- Tale of Two Wastelands (Phase 4: optional patches, unique items, Rock-It Launcher) ----
static struct {
    char name[64];
    int val;
} opt_patches[128];
static int n_opt_patches, opt_patches_loaded;

static const char *opt_patch_canon(const char *name) {
    if (!name) return name;
    if (!strcasecmp(name, "bEnableBigGunsSkill")) return "bEnableBigGuns";
    if (!strcasecmp(name, "bQttSelectShortKeys")) return "bQttSelect";
    return name;
}
static int opt_patch_find(const char *name) {
    name = opt_patch_canon(name);
    for (int i = 0; i < n_opt_patches; i++)
        if (!strcasecmp(opt_patches[i].name, name)) return i;
    return -1;
}
static void opt_patch_set_raw(const char *name, int val) {
    name = opt_patch_canon(name);
    if (!name || !name[0]) return;
    int i = opt_patch_find(name);
    if (i < 0) {
        if (n_opt_patches >= 128) return;
        i = n_opt_patches++;
        snprintf(opt_patches[i].name, sizeof opt_patches[i].name, "%s", name);
    }
    opt_patches[i].val = val;
}
static void opt_patches_load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    int in_patches = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *t = line;
        if (!strncmp(t, "\xef\xbb\xbf", 3)) t += 3;
        t += strspn(t, " \t");
        if (!*t || *t == ';' || *t == '#') continue;
        if (*t == '[') {
            char *e = strchr(t, ']');
            if (e) *e = 0;
            char *sec = t + 1;
            while (*sec == ' ' || *sec == '\t') sec++;
            char *se = sec + strlen(sec);
            while (se > sec && (se[-1] == ' ' || se[-1] == '\t')) *--se = 0;
            in_patches = e && (!strcasecmp(sec, "GamePatches") || !strcasecmp(sec, "Patches"));
            continue;
        }
        if (!in_patches) continue;
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = 0;
        char *ke = eq;
        while (ke > t && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;
        char *v = eq + 1;
        v += strspn(v, " \t");
        char *cm = strpbrk(v, ";#");
        if (cm) *cm = 0;
        char *ve = v + strlen(v);
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) *--ve = 0;
        char *end;
        long value = strtol(v, &end, !strncasecmp(v, "0x", 2) ? 16 : 10);
        if (*t && end != v && !*end && value >= INT32_MIN && value <= INT32_MAX)
            opt_patch_set_raw(t, (int)value);
    }
    fclose(f);
}
static void opt_patches_init(void) {
    if (opt_patches_loaded) return;
    opt_patches_loaded = 1;
    n_opt_patches = 0;
    static const char *const defaults[] = {
        "bEnableFO3Repair",    "uNPCPerks",          "bIgnoreDTDRFix",      "bProjImpactDmgFix",
        "bGameDaysPassedFix",  "bHardcoreNeedsFix",  "bNoFailedScriptLocks", "bDoublePrecision",
        "bVoiceModulationFix", "bCreatureSpreadFix", "bEnableBigGuns",      "bLocalizedDTDR",
        "bQttSelect",          "bEnableMines",       "bSneakBoundingBoxFix", "bLoadScreenFix",
        "bNPCWeaponMods",      "uWMChancePerLevel",  "uWMChanceMin",        "uWMChanceMax",
        "bEnableNVACAlerts",
    };
    for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
        opt_patch_set_raw(defaults[i], 0);
    if (rt_game_dir[0]) {
        char p[1500];
        snprintf(p, sizeof p, "%s/Data/NVSE/Plugins/jip_ln_nvse.ini", rt_game_dir);
        opt_patches_load_file(p);
        snprintf(p, sizeof p, "%s/Data/NVSE/Plugins/jip_nvse.ini", rt_game_dir);
        opt_patches_load_file(p);
    }
    int dtdr = opt_patch_find("bIgnoreDTDRFix");
    fme_jip_ignore_dtdr = (dtdr >= 0 && opt_patches[dtdr].val != 0);
    int proj_dmg = opt_patch_find("bProjImpactDmgFix");
    fme_jip_proj_impact_dmg = (proj_dmg >= 0 && opt_patches[proj_dmg].val != 0);
}
int fme_opt_patch(const char *name) {
    opt_patches_init();
    int i = opt_patch_find(name);
    return i >= 0 ? opt_patches[i].val : 0;
}
// The three menus have different callbacks but the same modifier priority.
// A zero result leaves the vanilla threshold and quantity dialog in charge.
int fme_jip_quantity(int count) {
    if (count <= 0 || !fme_opt_patch("bQttSelect")) return 0;
    if (fme_key_down(29) || fme_key_down(157)) return 1;
    return (fme_key_down(42) || fme_key_down(54)) ? count : 0;
}

int fme_jip_modulate(uint32_t ref) {
    if (!fme_opt_patch("bVoiceModulationFix") || !ptr_ok(ref)) return 0;
    uint32_t base = rds32(ref + 0x20);
    return ptr_ok(base) && !(rds8(base + 9) & 0x20);
}

// Apply all three pending AV changes before the normal hardcore tick. The
// original update sees zero deltas, so it cannot apply the changes twice.
void fme_jip_needs(uint32_t pc) {
    if (!ptr_ok(pc) || !fme_opt_patch("bHardcoreNeedsFix")) return;
    for (int i = 0; i < 12; i += 4) {
        uint32_t value = pc + 0x5d4 + i, delta = pc + 0x49c + i;
        wrsf(value, fmaxf(0, rdsf(value) + rdsf(delta)));
        wrsf(delta, 0);
    }
}

// Keep fractional hours and days between ticks. Rebase after loading a save,
// waiting, fast travel or an external edit to either global.
static struct {
    uint32_t owner;
    double hour, days;
} jip_time;

int fme_jip_clock(uint32_t globals, float seconds) {
    static const int lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (!ptr_ok(globals) || !fme_opt_patch("bGameDaysPassedFix")) {
        jip_time.owner = 0;
        return 0;
    }
    uint32_t fields[6];
    for (int i = 0; i < 6; i++) {
        uint32_t global = rds32(globals + i * 4);
        if (!ptr_ok(global)) return 0;
        fields[i] = global + 0x24;
    }
    double hour = rdsf(fields[3]), days = rdsf(fields[4]);
    double advance = (double)seconds * rdsf(fields[5]) / 3600.0;
    float m = rdsf(fields[1]), d = rdsf(fields[2]);
    if (!(advance >= 0 && advance <= 24 * 366 && hour >= 0 && hour <= 24 * 366 &&
          m >= 0 && m < 12 && d >= 1 && d <= 31 && isfinite(days))) return 0;
    if (!rds8(globals + 0x1c) && globals == jip_time.owner &&
        hour == (float)jip_time.hour && days == (float)jip_time.days) {
        hour = jip_time.hour;
        days = jip_time.days;
    } else {
        wrs8(globals + 0x1c, 0);
        days = trunc(days) + hour / 24.0;
    }
    hour += advance;
    days += advance / 24.0;
    if (hour > 24) {
        int month = (int)m, day = (int)d;
        do {
            hour -= 24;
            if (++day > lengths[month]) {
                day = 1;
                if (++month == 12) {
                    month = 0;
                    wrsf(fields[0], rdsf(fields[0]) + 1);
                }
            }
        } while (hour > 24);
        wrsf(fields[1], month);
        wrsf(fields[2], day);
        wrs32(globals + 0x18, rds32(globals + 0x18) + 1);
    }
    jip_time.owner = globals;
    jip_time.hour = hour;
    jip_time.days = days;
    wrsf(fields[3], (float)hour);
    wrsf(fields[4], (float)days);
    return 1;
}

// Own one extra reference for the lifetime of the guest, like JIP's static
// smart pointer. Reuse it when the player controller is constructed again.
static uint32_t jip_shape_ref;
static float jip_standing[5][4];
static int jip_crouched;

static uint32_t jip_vertices(uint32_t shape) {
    uint32_t data = ptr_ok(shape) ? rds32(shape + 8) : 0;
    return ptr_ok(data) ? rds32(data + 0x40) : 0;
}

uint32_t fme_jip_player_shape(uint32_t context, uint32_t controller, uint32_t stack) {
    if (!fme_opt_patch("bSneakBoundingBoxFix") || !ptr_ok(context) || !ptr_ok(controller) ||
        !fx || !fx->call || !fx->call_this || !fx->alloc) return 0;
    uint32_t node = rds32(context + 0x80);
    uint32_t actor = ptr_ok(node) ? rds32(node + 0xcc) : 0;
    if (!ptr_ok(actor) || actor != player()) return 0;
    if (jip_shape_ref) return jip_shape_ref;
    // This hook runs before the original PUSH, with no return address on
    // the stack. The two vectors start 8 and 28 bytes past the radius.
    uint32_t args[] = {stack + 0x2c, stack + 0x40, rds32(stack + 0x24), rds32(controller + 0x470)};
    uint32_t shape = fx->call(0xc70de0, 4, args);
    uint32_t vertices = jip_vertices(shape);
    if (!ptr_ok(vertices)) return 0;
    uint32_t ref = fx->alloc(4);
    if (!ptr_ok(ref)) return 0;
    wrs32(ref, 0);
    fx->call_this(0x66b0d0, ref, 1, &shape);
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++)
            jip_standing[i][j] = rdsf(vertices + 0x20 + i * 0x30 + j * 4);
    jip_shape_ref = ref;
    return ref;
}

void fme_jip_sneak(uint32_t pc) {
    if (!jip_shape_ref || !ptr_ok(pc)) return;
    uint32_t movement = rds32(pc + 0x190);
    if (!ptr_ok(movement)) return;
    int sneak = fme_opt_patch("bSneakBoundingBoxFix") && (rds32(movement + 0x94) & 0xc00) == 0x400;
    if (sneak == jip_crouched) return;
    uint32_t vertices = jip_vertices(rds32(jip_shape_ref));
    if (!ptr_ok(vertices)) return;
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++) {
            float z = jip_standing[i][j];
            wrsf(vertices + 0x20 + i * 0x30 + j * 4, sneak && z >= 0 ? z - 6 : z);
        }
    jip_crouched = sneak;
}

static int c_getoptionalpatch(const FMECall *c, double *r) {
    ARGS(1);
    opt_patches_init();
    int i = opt_patch_find(a[0].s);
    *r = i >= 0 ? opt_patches[i].val : 0;
    return 1;
}
static int c_setoptionalpatch(const FMECall *c, double *r) {
    ARGS(2);
    opt_patches_init();
    if (a[0].s[0]) {
        opt_patch_set_raw(a[0].s, (int)a[1].u);
        if (!strcasecmp(opt_patch_canon(a[0].s), "bIgnoreDTDRFix"))
            fme_jip_ignore_dtdr = ((int)a[1].u != 0);
        if (!strcasecmp(opt_patch_canon(a[0].s), "bProjImpactDmgFix"))
            fme_jip_proj_impact_dmg = ((int)a[1].u != 0);
        *r = 1;
    }
    return 1;
}

static uint32_t unique_items[512];
static int n_unique_items;
int fme_is_item_unique(uint32_t form_id) {
    return idset_has(unique_items, n_unique_items, form_id);
}
static int c_toggleitemunique(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u < 0x10000u) return 1;
    int add = a[1].u != 0;
    if (rds8(a[0].u + 4) == 85) {
        for (uint32_t m = a[0].u + 0x18u; m; m = rds32(m + 4)) {
            uint32_t item = rds32(m);
            if (item >= 0x10000u) idset_update(unique_items, &n_unique_items, 512, FORM_ID(item), add);
        }
    } else {
        idset_update(unique_items, &n_unique_items, 512, FORM_ID(a[0].u), add);
    }
    *r = 1;
    return 1;
}

static uint32_t rock_it_launcher_id;
uint32_t fme_rock_it_launcher_id(void) {
    return rock_it_launcher_id;
}
static int c_initrockitlauncher(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u >= 0x10000u && rds8(a[0].u + 4) == 40) {
        rock_it_launcher_id = FORM_ID(a[0].u);
        *r = 1;
    }
    return 1;
}

// Fast O(1) DataHandler::LookupTopicFromTopicInfo (0x61a310): avoids O(N^2) dialogue scan on large load orders (TTW).
typedef struct {
    uint32_t info;
    uint32_t topic;
} TopicInfoEntry;
static TopicInfoEntry *topic_map;
static uint32_t topic_map_cap, topic_map_used;
static pthread_mutex_t topic_map_mu = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t topic_hash(uint32_t k) {
    k ^= k >> 16;
    k *= 0x7feb352du;
    k ^= k >> 15;
    k *= 0x846ca68bu;
    k ^= k >> 16;
    return k;
}
static void topic_map_grow(uint32_t new_cap) {
    TopicInfoEntry *nt = calloc(new_cap, sizeof *nt);
    if (!nt) return;
    uint32_t mask = new_cap - 1u;
    for (uint32_t i = 0; i < topic_map_cap; i++) {
        if (!topic_map[i].info) continue;
        uint32_t idx = topic_hash(topic_map[i].info) & mask;
        while (nt[idx].info)
            idx = (idx + 1u) & mask;
        nt[idx] = topic_map[i];
    }
    free(topic_map);
    topic_map = nt;
    topic_map_cap = new_cap;
}
static void topic_map_put(uint32_t info, uint32_t topic) {
    if (info < 0x10000u) return;
    pthread_mutex_lock(&topic_map_mu);
    if (!topic_map) topic_map_grow(262144u);
    else if ((uint64_t)topic_map_used * 5u >= (uint64_t)topic_map_cap * 3u) topic_map_grow(topic_map_cap * 2u);
    if (topic_map) {
        uint32_t mask = topic_map_cap - 1u;
        uint32_t idx = topic_hash(info) & mask;
        while (topic_map[idx].info && topic_map[idx].info != info)
            idx = (idx + 1u) & mask;
        if (!topic_map[idx].info) {
            topic_map[idx].info = info;
            topic_map_used++;
        }
        topic_map[idx].topic = topic;
    }
    pthread_mutex_unlock(&topic_map_mu);
}
void fme_topic_init(uint32_t info) {
    topic_map_put(info, 0);
}
void fme_topic_bind(uint32_t info, uint32_t topic) {
    if (topic >= 0x10000u) topic_map_put(info, topic);
}
int fme_topic_lookup(uint32_t info, uint32_t *out) {
    if (info < 0x10000u) {
        *out = 0;
        return 1;
    }
    int found = 0;
    uint32_t res = 0;
    pthread_mutex_lock(&topic_map_mu);
    if (topic_map) {
        uint32_t mask = topic_map_cap - 1u;
        uint32_t idx = topic_hash(info) & mask;
        while (topic_map[idx].info) {
            if (topic_map[idx].info == info) {
                res = topic_map[idx].topic;
                found = 1;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    pthread_mutex_unlock(&topic_map_mu);
    if (found) *out = res;
    return found;
}

// JIP, JohnnyGuitar and ShowOff commands used by the Viva New Vegas base profile.
// All pointers below are guest virtual addresses. Never hold a guest object across frames.
extern int fme_showoff_read(const FMECall *, double *);
extern int fme_showoff_clear(const FMECall *, double *);
extern int fme_showoff_save(const FMECall *, double *);
static IniVal *cached_setting(const FMECall *c, const char *key, const char *file) {
    if (*file == '/' || *file == '\\' || strchr(file, ':') || strlen(file) >= 124) return NULL;
    FMEArg f = {.type = FME_PARAM_STRING};
    snprintf(f.s, sizeof f.s, "%s", file);
    for (char *p = f.s; *p; p++)
        if (*p == '\\')
            *p = '/';
    // ShowOff starts in Data/Config. A single parent is valid for native
    // settings files immediately under Data/NVSE/Plugins, and for MCM Extender's
    // read-only translation INIs under Data/MCM/Translations, never arbitrary paths.
    if (strstr(f.s, "..")) {
        static const char p_nvse[] = "../NVSE/Plugins/", p_mcm[] = "../MCM/Translations/";
        const char *leaf = NULL;
        if (!strncasecmp(f.s, p_nvse, sizeof p_nvse - 1)) leaf = f.s + sizeof p_nvse - 1;
        else if (!strncasecmp(f.s, p_mcm, sizeof p_mcm - 1)) leaf = f.s + sizeof p_mcm - 1;
        else return NULL;
        const char *ext = strrchr(leaf, '.');
        if (!*leaf || strchr(leaf, '/') || strstr(leaf, "..") || (ext && strcasecmp(ext, ".ini"))) return NULL;
    }
    char name[128], trim[128];
    snprintf(trim, sizeof trim, "%s", key);
    size_t len = strlen(trim);
    while (len && isspace((unsigned char)trim[len - 1]))
        trim[--len] = 0;
    return ini_arg(c, trim, &f, 0, name, sizeof name);
}
const char *fme_cached_string(const FMECall *c, const char *key, const char *file, const char *fallback) {
    IniVal *v = cached_setting(c, key, file);
    return v ? v->val : fallback;
}
double fme_cached_ini(const FMECall *c, const char *key, const char *file, double fallback) {
    IniVal *v = cached_setting(c, key, file);
    if (!v)
        return fallback;
    char *end;
    double d = strtod(v->val, &end);
    return end == v->val ? fallback : d;
}
int fme_clear_ini(const char *file) {
    char name[128];
    ini_normalize_name(file, name, sizeof name);
    if (!strcasecmp(name, "../NVSE/Plugins/nvse_stewie_tweaks.ini"))
        stewie_overrides_loaded = 0;
    int cleared = 0;
    for (int i = nloaded - 1; i >= 0; i--)
        if (!strcasecmp(name, ini_loaded[i])) {
            --nloaded;
            if (i != nloaded)
                memcpy(ini_loaded[i], ini_loaded[nloaded], sizeof ini_loaded[i]);
            cleared = 1;
        }
    int keep = 0;
    for (int i = 0; i < nini; i++)
        if (strcasecmp(ini[i].file, name))
            ini[keep++] = ini[i];
        else free(ini[i].val);
    cleared |= keep != nini;
    nini = keep;
    return cleared;
}
int fme_save_ini(const char *file) {
    char name[128];
    ini_normalize_name(file, name, sizeof name);
    return ini_save(name);
}

// The itr-nvse script runner registers an MCMExtUpdate callback that
// invokes ReloadPluginConfig. Only enable the implemented toggle when its
// config explicitly requests it. Never choose a response to a multi-way prompt.
static int itr_quick_close = -1;
static int itr_bool(const char *key) {
    IniVal *entry = ini_find("itr-nvse.ini", "Tweaks", key, 0);
    return entry && atoi(entry->val) != 0;
}
int fme_reload_itr(void) {
    const char *file = "itr-nvse.ini";
    fme_clear_ini(file);
    ini_load(file);
    IniVal *entry = ini_find(file, "Tweaks", "bMessageBoxQuickClose", 0);
    itr_quick_close = entry && atoi(entry->val) != 0;
    fme_itr_kill_actor_xp_fix = itr_bool("bKillActorXPFix");
    fme_itr_los_crash_fix = itr_bool("bGetLineOfSightCrashFix");
    fme_itr_slowmo_physics_fix = itr_bool("bSlowMotionPhysicsFix");
    fme_itr_vats_projectile_fix = itr_bool("bVATSProjectileFix");
    fme_itr_armor_dtdr_fix = itr_bool("bArmorDTDRFix");
    fme_itr_combat_item_timer_fix = itr_bool("bCombatItemTimerFix");
    // bAltTabMute is already provided by FNVApp focus handling.
    fme_itr_save_size = itr_bool("bSaveFileSize");
    fme_itr_lockpick_karma = itr_bool("bLockpickOwnerKarmaFix");
    fme_itr_door_pinch = itr_bool("bDoorPinchFix");
    IniVal *distance = ini_find(file, "DoorPinchFix", "iDistance", 0);
    IniVal *timeout = ini_find(file, "DoorPinchFix", "iTimeoutMs", 0);
    itr_door_distance = distance ? atoi(distance->val) : 140;
    itr_door_timeout = timeout ? atoi(timeout->val) : 8000;
    if (itr_door_distance < 32) itr_door_distance = 32;
    if (itr_door_timeout < 1000) itr_door_timeout = 1000;
    fme_itr_door_ownership = itr_bool("bDoorPackageOwnershipFix");
    fme_itr_music_reset = itr_bool("bMusicResetOnLoad");
    fme_itr_detection_guard = itr_bool("bDetectionFollowerCrashFix");
    fme_itr_pathing_guard = itr_bool("bPathingNullActorFix");
    fme_itr_navmesh_guard = itr_bool("bNavMeshInfoCrashFix");
    fme_itr_havok_guard = itr_bool("bInitHavokCrashFix");
    if (getenv("FME_EVENT_TRACE") && entry && fx && fx->log)
        fx->log("itr: quick close = %d", itr_quick_close);
    return entry != NULL;
}
// MCM changes can reload itr during gameplay. Only the startup path may
// clean the previous session's console log, never a log from this session.
static void itr_startup(void) {
    if (!rt_game_dir[0]) return;
    fme_reload_itr();
    IniVal *clean = ini_find("itr-nvse.ini", "Tweaks", "bConsoleLogCleaner", 0);
    if (clean && !strcmp(clean->val, "1")) {
        char path[1500];
        snprintf(path, sizeof path, "%s/fnv_console.log", rt_game_dir);
        struct stat st;
        if (!lstat(path, &st) && S_ISREG(st.st_mode)) unlink(path);
    }
}
// The list also has decoration tiles. Only the MM_Button children are choices.
static uint32_t itr_only_button(uint32_t list) {
    if (!list) return 0;
    uint32_t button = 0, node = rds32(list + 4);
    for (unsigned i = 0; node && i < 64; i++, node = rds32(node)) {
        uint32_t tile = rds32(node + 8);
        uint32_t name = tile ? rds32(tile + 0x20) : 0;
        if (!name || strcasecmp((char *)gp(name), "MM_Button")) continue;
        if (button) return 0;
        button = tile;
    }
    return node ? 0 : button;
}
static unsigned top_menu_id(uint32_t im) {
    unsigned top = 0;
    for (unsigned i = 0; i < 10; i++) {
        unsigned id = rds32(im + 0x114 + 4 * i);
        if (!id) break;
        top = id;
    }
    return top;
}
static void itr_frame(void) {
    static int was_down;
    if (itr_quick_close < 0) fme_reload_itr();
    if (!itr_quick_close) return;
    uint32_t msg = rds32(0x011da4f0u); // MessageMenu singleton
    if (!msg) {
        was_down = 0;
        return;
    }
    int down = fme_key_down(28) || fme_key_down(57);
    int pressed = down && !was_down;
    was_down = down;
    if (!pressed || !menu_mode()) return;
    uint32_t im = rds32(0x011d8a80u);
    // Keyboard navigation may leave focus empty. Check the top of the
    // menu stack in that case, just like GetActiveMenuMode.
    uint32_t active = rds32(im + 0xd0);
    if (active ? active != msg : top_menu_id(im) != 1001) return;
    uint32_t tile = itr_only_button(rds32(msg + 0x38)); // MM_ButtonList, tile ID 4
    if (!tile) return;
    // MessageMenu::HandleClick expects ID 7 and the actual selected tile.
    fx->call_this(0x007aa070, msg, 2, (uint32_t[]){7, tile});
    if (getenv("FME_EVENT_TRACE")) fx->log("itr: acknowledged single-button message");
}

static int c_exact_xp(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t p = player(), q[] = {24, a[0].u, 0};
    if (p) {
        fx->call_this(rds32(rds32(p) + 0x3a8), p, 3, q);
        uint32_t audio = rds32(0x11f6d98), s[] = {0x106f354, 0x121};
        if (audio)
            fx->call_this(0xad7fa0, audio, 2, s);
    }
    return 1;
}
static int c_ref_flag(const FMECall *c, double *r) {
    ARGS(1);
    if (c->this_obj)
        *r = !!(rds32(c->this_obj + 8) & a[0].u);
    return 1;
}
static int c_change_ref_flag(const FMECall *c, double *r) {
    ARGS(2);
    if (c->this_obj) {
        uint32_t p = c->this_obj + 8, v = rds32(p);
        wrs32(p, a[1].u ? v | a[0].u : v & ~a[0].u);
    }
    return 1;
}
static int c_persist_ref(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ref = c->this_obj, on = !!a[0].u;
    if (ref && !!(rds32(ref + 8) & 0x400) != on)
        fx->call_this(0x565480, ref, 1, &on);
    return 1;
}
static int c_projectile_flag(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u && FORM_TYPE(a[0].u) == 0x33 && a[1].u < 16)
        *r = (rds16(a[0].u + 0x60) >> a[1].u) & 1;
    return 1;
}
static int c_set_projectile_flag(const FMECall *c, double *r) {
    ARGS(3);
    if (a[0].u && FORM_TYPE(a[0].u) == 0x33 && a[1].u < 16) {
        uint32_t p = a[0].u + 0x60, v = rds16(p), mask = 1u << a[1].u;
        wrs16(p, a[2].u ? v | mask : v & ~mask);
    }
    return 1;
}
static int c_world_flag(const FMECall *c, double *r) {
    ARGS(3);
    if (a[0].u && FORM_TYPE(a[0].u) == 0x41 && a[1].u < 8) {
        uint32_t p = a[0].u + 0x4c, v = rds8(p), mask = 1u << a[1].u;
        wrs8(p, a[2].u ? v | mask : v & ~mask);
    }
    return 1;
}
static int c_get_proj_expl(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u && FORM_TYPE(a[0].u) == 0x33)
        ret_fid(r, rds32(a[0].u + 0x84));
    return 1;
}
static int c_set_proj_expl(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u && FORM_TYPE(a[0].u) == 0x33 && (!a[1].u || FORM_TYPE(a[1].u) == 0x51))
        wrs32(a[0].u + 0x84, a[1].u);
    return 1;
}
static int c_ammo_proj(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u && FORM_TYPE(a[0].u) == 41)
        ret_fid(r, rds32(a[0].u + 0xb4));
    return 1;
}
static int c_explosion_number(const FMECall *c, double *r) {
    ARGS(2);
    static const uint8_t offsets[] = {0x74, 0x78, 0x7c, 0x8c, 0x98, 0x9c, 0xa0, 0xa4};
    if (a[0].u && FORM_TYPE(a[0].u) == 0x51 && a[1].u < sizeof offsets) {
        uint32_t p = a[0].u + offsets[a[1].u];
        *r = a[1].u == 7 ? rds8(p) : rdsf(p);
    }
    return 1;
}
static int c_explosion_form(const FMECall *c, double *r) {
    ARGS(2);
    static const uint8_t offsets[] = {0x80, 0x84, 0x94, 0x90, 0x70, 0x58};
    if (a[0].u && FORM_TYPE(a[0].u) == 0x51 && a[1].u < sizeof offsets)
        ret_fid(r, rds32(a[0].u + offsets[a[1].u]));
    return 1;
}
static int is_proj_ref(uint32_t f) {
    uint32_t t = f ? FORM_TYPE(f) : 0;
    return (t >= 0x3d && t <= 0x40) || t == 0x69;
}
static int c_projectile_weapon(const FMECall *c, double *r) {
    *r = 0;
    if (is_proj_ref(c->this_obj))
        ret_fid(r, rds32(c->this_obj + 0xf8));
    return 1;
}
static int c_proj_source_set(const FMECall *c, double *r) {
    ARGS(1);
    if (is_proj_ref(c->this_obj))
        wrs32(c->this_obj + 0xfc, a[0].u);
    return 1;
}
static int c_detonation(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t p = c->this_obj, b = p ? rds32(p + 0x20) : 0;
    if (p && FORM_TYPE(p) == 0x3e && b && FORM_TYPE(b) == 0x33 && (rds16(b + 0x60) & 4))
        wrsf(p + 0xe4, a[0].f);
    return 1;
}
static uint32_t weapon_sound_slot(uint32_t f, uint32_t i) {
    if (!f || FORM_TYPE(f) != 40 || i > 13)
        return 0;
    return f + (i < 12 ? 0x21c + 4 * i : 0xec + 4 * (i - 12));
}
static int c_sound_get(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t p = weapon_sound_slot(a[0].u, a[1].u);
    if (p)
        ret_fid(r, rds32(p));
    return 1;
}
static int c_sound_set(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t p = weapon_sound_slot(a[0].u, a[1].u);
    if (p && (!a[2].u || FORM_TYPE(a[2].u) == 13))
        wrs32(p, a[2].u);
    return 1;
}
static int c_shell_model(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u && FORM_TYPE(a[0].u) == 40) {
        uint32_t s = gstrdup(a[1].s), args[] = {s, 0};
        fx->call_this(FNV_BSSTRING_SET, a[0].u + 0x1d4, 2, args);
        gfree(s);
    }
    return 1;
}
static int c_perk_function(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t e = perk_entry(a[0].u, (int)a[1].u);
    *r = e && rds32(e) == VT_ENTRYPOINT_ENTRY ? (int)rds8(e + 8) : -1;
    return 1;
}
static uint32_t perk_second(uint32_t perk, int i) {
    uint32_t e = perk_entry(perk, i), d = e && rds32(e) == VT_ENTRYPOINT_ENTRY ? rds32(e + 12) : 0;
    return d && rds32(d) == 0x01046300u ? d + 8 : 0;
}
static int c_perk_get2(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t p = perk_second(a[0].u, a[1].u);
    *r = p ? rdsf(p) : -1;
    return 1;
}
static int c_perk_set2(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t p = perk_second(a[0].u, a[1].u);
    if (p)
        wrsf(p, a[2].f);
    return 1;
}
static int c_effect_number(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t e = effect_item(a[0].u, a[1].u);
    if (e && a[2].u < 4)
        *r = (int32_t)rds32(e + 4 * a[2].u);
    return 1;
}
static int c_effect_base_set(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t e = effect_item(a[0].u, a[1].u), b = base_effect(a[2].u);
    if (e && b) {
        wrs32(e + 0x14, b);
        wrs32(e + 0x10, rds32(b + 0x9c));
    }
    return 1;
}
static int c_template_mask(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[1].u ? a[1].u : is_actor(c->this_obj) ? rds32(c->this_obj + 0x20) : 0;
    if (f && (FORM_TYPE(f) == 42 || FORM_TYPE(f) == 43))
        *r = !!(rds16(f + 0x4a) & a[0].u);
    return 1;
}
static int c_skeleton(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u, path = 0;
    for (int i = 0; f && i < 32 && (FORM_TYPE(f) == 42 || FORM_TYPE(f) == 43); i++) {
        path = rds32(f + 0xe0);
        if (!(rds16(f + 0x4a) & 64))
            break;
        f = rds32(f + 0x54);
    }
    *r = fme_str_new(path ? (char *)gp(path) : "", mod_of(c));
    return 1;
}
static int c_ragdolled(const FMECall *c, double *r) {
    uint32_t p = is_actor(c->this_obj) ? rds32(c->this_obj + 0x68) : 0;
    *r = p && rds32(p + 0x28) <= 1 && rds8(p + 0x13c) == 1;
    return 1;
}
static int c_cripple(const FMECall *c, double *r) {
    ARGS(2);
    if (is_actor(c->this_obj) && a[0].u <= 6) {
        uint32_t q[] = {25 + a[0].u, 0xc2c80000u, a[1].u}; // -100.0f
        fx->call_this(rds32(rds32(c->this_obj) + 0x3ac), c->this_obj, 3, q);
    }
    return 1;
}
static int c_actor_level_list(const FMECall *c, double *r) {
    ARGS(1);
    if (a[0].u > 3)
        return 1;
    uint32_t pm = 0x11e0e80, objects = rds32(pm + 8), offset = pm + 4 * a[0].u;
    uint32_t first = rds32(offset + 0x14), end = rds32(offset + 0x24);
    if (!objects || end > rds16(pm + 12))
        return 1;
    uint32_t arr = 0;
    for (uint32_t i = first; i < end; i++) {
        uint32_t f = rds32(objects + 4 * i);
        if (!is_actor(f))
            continue;
        if (!arr)
            arr = fme_arr_new(ARR_ARRAY, mod_of(c));
        fme_arr_push(arr, &(Val){.type = V_FORM, .form = FORM_ID(f)});
    }
    *r = arr;
    return 1;
}
// ActiveEffect stores a MagicItem component, not its owning TESForm.
static uint32_t magic_owner(uint32_t mi) {
    if (mi < 0x10030)
        return 0;
    uint32_t t = FORM_TYPE(mi - 0x18);
    if (t == 19 || t == 20)
        return mi - 0x18;
    t = FORM_TYPE(mi - 0x30);
    return t == 29 || t == 47 ? mi - 0x30 : 0;
}
static int c_temp_effects(const FMECall *c, double *r) {
    *r = 0;
    if (!is_actor(c->this_obj))
        return 1;
    uint32_t target = c->this_obj + 0x94, head = fx->call_this(rds32(rds32(target) + 8), target, 0, NULL), arr = 0;
    for (uint32_t n = head; n; n = rds32(n + 4)) {
        uint32_t e = rds32(n);
        if (!e || !rds8(e + 0x10) || rds8(e + 0x13))
            continue;
        uint32_t item = rds32(e + 12), base = item ? rds32(item + 0x14) : 0, f = magic_owner(rds32(e + 8));
        if (!base || !f || (int32_t)rds32(item + 8) <= 0)
            continue;
        uint32_t kind = rds32(base + 0x98), flags = rds32(base + 0x58);
        if (kind && !(kind == 1 && (flags & 0x2000)) && !(kind >= 11 && kind <= 13) && kind != 24 && kind <= 33)
            continue;
        uint32_t caster = rds32(e + 0x28),
                 actor = caster ? fx->call_this(rds32(rds32(caster) + 0x2c), caster, 0, NULL) : 0;
        double duration = rdsf(e + 0x20), left = duration - rdsf(e + 4);
        Val values[] = {{.type = V_FORM, .form = FORM_ID(f)},
                        {.type = V_FORM, .form = FORM_ID(base)},
                        {.type = V_NUM, .n = (flags & 2) ? (double)(int32_t)rds32(item) : fabs(rdsf(e + 0x1c))},
                        {.type = V_NUM, .n = left},
                        {.type = V_FORM, .form = id_of(actor)},
                        {.type = V_NUM, .n = duration}};
        if (!arr)
            arr = fme_arr_new(ARR_ARRAY, mod_of(c));
        uint32_t sub = fme_arr_new(ARR_ARRAY, mod_of(c));
        for (int i = 0; i < 6; i++)
            fme_arr_push(sub, &values[i]);
        fme_arr_push(arr, &(Val){.type = V_ARR, .arr = sub});
        Arr *rows = fme_arr(arr);
        for (uint32_t j = rows->n - 1; j > 0; j--) {
            Val *prev = &rows->el[j - 1].v;
            if (fme_arr(prev->arr)->el[3].v.n <= left)
                break;
            rows->el[j].v = *prev;
            prev->arr = sub;
        }
    }
    *r = arr;
    return 1;
}
int fme_item_health(uint32_t, float, int);
uint32_t fme_slot_data(uint32_t, int, float *, uint32_t *);
int fme_restore_slot(uint32_t, uint32_t, float, uint32_t, int, int);
static int c_item_health(const FMECall *c, double *r) {
    ARGS(2);
    *r = fme_item_health(c->this_obj, a[0].f, a[1].u);
    return 1;
}
static int c_no_unequip(const FMECall *c, double *r) {
    uint32_t l = fme_invref_stack_list(c->this_obj);
    *r = l && extra_of(l, 0x3e);
    return 1;
}
static int c_slot_data(const FMECall *c, double *r) {
    ARGS(1);
    if (!is_actor(c->this_obj))
        return 1;
    float hp;
    uint32_t mods, obj = fme_slot_data(c->this_obj, a[0].u, &hp, &mods);
    if (obj) {
        uint32_t arr = fme_arr_new(ARR_ARRAY, mod_of(c));
        fme_arr_push(arr, &(Val){.type = V_FORM, .form = FORM_ID(obj)});
        fme_arr_push(arr, &(Val){.type = V_NUM, .n = hp});
        fme_arr_push(arr, &(Val){.type = V_NUM, .n = mods});
        *r = arr;
    }
    return 1;
}
static int c_restore_slot(const FMECall *c, double *r) {
    ARGS(3);
    Arr *arr = fme_arr(a[0].u);
    if (!is_actor(c->this_obj) || !arr || arr->n != 3 || arr->el[0].v.type != V_FORM || arr->el[1].v.type != V_NUM ||
        arr->el[2].v.type != V_NUM)
        return 1;
    uint32_t f = fx->lookup_form(arr->el[0].v.form);
    if (f)
        *r = fme_restore_slot(c->this_obj, f, arr->el[1].v.n, arr->el[2].v.n, a[1].u, !HAS(2) || a[2].u);
    return 1;
}
static int c_array_cat(const FMECall *c, double *r) {
    ARGS(3);
    Arr *dest = fme_arr(a[0].u), *src = fme_arr(a[1].u);
    if (!dest || !src || dest->kind != src->kind || !src->n)
        return 1;
    // A self-concatenation may reallocate the element buffer.
    uint32_t count = src->n;
    for (uint32_t i = 0; i < count; i++) {
        ArrEl el = src->el[i];
        if (dest->kind == ARR_ARRAY)
            fme_arr_push(a[0].u, &el.v);
        else if (src != dest && (a[2].u || !fme_arr_get(a[0].u, &el.key)))
            fme_arr_set(a[0].u, &el.key, &el.v);
    }
    *r = 1;
    return 1;
}
// One auxiliary slot per key. A private prefix keeps maps separate from ordinary aux variables.
// Preserve the temporary (*) and shared (_) name conventions for co-saves.
enum MapOp { MAP_TYPE, MAP_FLOAT, MAP_REF, MAP_ADD_FLOAT, MAP_ADD_REF, MAP_STRING, MAP_ADD_STRING, MAP_ERASE, MAP_KEYS, MAP_DROP };
static int refmap(const FMECall *c, double *r, enum MapOp op) {
    int set = op == MAP_ADD_FLOAT || op == MAP_ADD_REF || op == MAP_ADD_STRING;
    FMEArg a[3] = {{0}}, index = {.type = FME_PARAM_INT};
    *r = 0;
    if (!fx->extract_args(c, a, op >= MAP_KEYS ? 1 : set ? 3 : 2) || !a[0].s[0])
        return 1;
    FMEArg name = {.type = FME_PARAM_STRING};
    const char *s = a[0].s;
    if (snprintf(name.s, sizeof name.s, "%s%s\x1f%s", s[0] == '*' ? "*" : "", aux_mod(c, s) == 0xff ? "_" : "", s) >=
        48)
        return 1;
    if (op >= MAP_KEYS) {
        uint8_t mod = aux_mod(c, name.s);
        for (int i = naux - 1; i >= 0; i--) {
            Aux *v = aux + i;
            if (v->mod != mod || strcasecmp(v->name, name.s))
                continue;
            if (op == MAP_DROP) {
                aux_drop(v);
                *r = 1;
            } else {
                if (!*r)
                    *r = fme_arr_new(ARR_ARRAY, mod_of(c));
                fme_arr_push((uint32_t)*r, &(Val){.type = V_FORM, .form = v->owner});
            }
        }
    } else if (op == MAP_ERASE) {
        Aux *v = aux_find(c,name.s,aux_owner(c,&a[1]),0);
        if (v) { aux_drop(v); *r = 1; }
    } else if (set) {
        AuxVal *v = aux_slot(c, &name, &index, &a[2]);
        if (v) {
            v->type = op == MAP_ADD_FLOAT ? AUX_FLOAT : op == MAP_ADD_STRING ? AUX_STR : AUX_REF;
            if (op == MAP_ADD_STRING) v->s = strdup(a[1].s);
            v->n = op == MAP_ADD_FLOAT ? a[1].d : op == MAP_ADD_REF ? id_of(a[1].u) : 0;
            *r = 1;
        }
    } else {
        AuxVal *v = aux_get(c, &name, &index, &a[1]);
        if (v) {
            if (op == MAP_STRING && v->type == AUX_STR) *r = fme_str_new(v->s, mod_of(c));
            if (op == MAP_TYPE)
                *r = v->type;
            if (op == MAP_FLOAT && v->type == AUX_FLOAT)
                *r = v->n;
            if (op == MAP_REF && v->type == AUX_REF) {
                uint32_t id = (uint32_t)v->n;
                memcpy(r, &id, 4);
            }
        }
    }
    return 1;
}
#define MAP_COMMAND(fn, kind)                                                                                          \
    static int fn(const FMECall *c, double *r) {                                                                       \
        return refmap(c, r, kind);                                                                                     \
    }
MAP_COMMAND(c_map_type, MAP_TYPE)
MAP_COMMAND(c_map_float, MAP_FLOAT)
MAP_COMMAND(c_map_ref, MAP_REF)
MAP_COMMAND(c_map_set_float, MAP_ADD_FLOAT)
MAP_COMMAND(c_map_set_ref, MAP_ADD_REF)
MAP_COMMAND(c_map_keys, MAP_KEYS)
MAP_COMMAND(c_map_drop, MAP_DROP)
MAP_COMMAND(c_map_erase, MAP_ERASE)
MAP_COMMAND(c_map_string, MAP_STRING)
MAP_COMMAND(c_map_set_string, MAP_ADD_STRING)
#undef MAP_COMMAND

uint32_t fme_edid_find(const char *);
static int c_editor_lookup(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t id = fme_edid_find(a[0].s);
    memcpy(r, &id, 4);
    return 1;
}
static int c_message_time(const FMECall *c, double *r) {
    (void)c;
    *r = 2.0; // JIP's default UI message duration in seconds
    return 1;
}
// Hooks may fire on worker threads. Match filters at capture time, queue only IDs,
// and invoke the scripts after releasing the mutex (callbacks can register more).
enum VEvent {
    COMPLETE,
    STOP,
    PERK_ADD,
    PERK_REMOVE,
    PLAYER_AV,
    PROCESS,
    ACTION,
    GROUP,
    RAGDOLL,
    CRITICAL,
    CONTROL_DOWN, CONTROL_UP, MOUSEOVER, UI_DELTA, SLEEP_WAIT,
    SETTINGS_UPDATE,
    DIALOG_TOPIC,
    QUEST_STAGE,
    NOTE_ADDED,
    CROSSHAIR,
    V_EVENT_COUNT
};
typedef struct {
    uint32_t script, filter, source, weapon, flags;
    int number;
} VHandler;
typedef struct {
    uint32_t script, self;
    int count;
    Val args[3];
} VCall;
static pthread_mutex_t vmu = PTHREAD_MUTEX_INITIALIZER;
static VHandler vh[V_EVENT_COUNT][128];
static int nvhandlers[V_EVENT_COUNT];
static _Atomic unsigned listeners;
static VCall pending[512];
static int npending;
static struct { uint32_t script, self, cell; } cells[256];
static uint32_t emittance_weather;
static void vnv_clear_records(void) __attribute__((unused));
static void vnv_clear_callbacks(void);
static void vnv_nodes_reset(void);
static int v_is_johnny(enum VEvent kind) {
    return kind <= PROCESS || kind == CROSSHAIR || kind == SETTINGS_UPDATE || kind == UI_DELTA || kind == SLEEP_WAIT;
}
static void extra_cam_detach(uint32_t cam) {
    if (!cam || !ptr_ok(cam)) return;
    uint32_t parent = rds32(cam + 0x18u);
    if (ptr_ok(parent)) {
        uint32_t vt = rds32(parent);
        uint32_t fn = ptr_ok(vt) ? rds32(vt + 0xE8u) : 0;
        if (fn && fx && fx->call_this) fx->call_this(fn, parent, 1, &cam);
    }
    wrs32(cam + 0x18u, 0);
}
static void vnv_reset(void) {
    vnv_clear_callbacks();
    vnv_nodes_reset();
    memset(cells, 0, sizeof cells);
    nlater = 0;
    emittance_weather = 0;
    fme_last_combat_xp_ms = 0;
    fme_recent_combat_ms = 0;
    fme_breath_underwater = 0;
    fme_vats_menu_pressed = 0;
    fme_vats_controller_lt = 0;
    memset(fme_cloud_phase, 0, sizeof fme_cloud_phase);
    fme_dia_frame_state = 0;
    for (int i = 0; i < 16; i++) {
        if (extra_cams[i].cam) extra_cam_detach(extra_cams[i].cam);
    }
    memset(extra_cams, 0, sizeof extra_cams);
    extra_cam_culler = 0;
    grt_culling_proc = 0;
    in_extra_camera_render = 0;
    pthread_mutex_lock(&vmu);
    npending = 0;
    for (int k = 0; k < V_EVENT_COUNT; k++) {
        if (!v_is_johnny((enum VEvent)k)) continue;
        int w = 0;
        for (int i = 0; i < nvhandlers[k]; i++)
            if (!(vh[k][i].flags & 1u)) vh[k][w++] = vh[k][i];
        nvhandlers[k] = w;
    }
    unsigned mask = 0;
    for (int k = 0; k < V_EVENT_COUNT; k++)
        if (nvhandlers[k]) mask |= 1u << k;
    atomic_store(&listeners, mask);
    pthread_mutex_unlock(&vmu);
}
static int vregister(const FMECall *c, double *r, enum VEvent kind, int n) {
    FMEArg a[5] = {{0}};
    *r = 0;
    if (!fx->extract_args(c, a, n))
        return 1;
    int johnny = v_is_johnny(kind);
    uint32_t script = a[johnny].u;
    if (!script || FORM_TYPE(script) != 0x11)
        return 1;
    VHandler h = {.script = FORM_ID(script), .number = -1};
    if (johnny) {
        h.flags = a[2].u;
        if (kind == PLAYER_AV || kind == UI_DELTA || kind == SLEEP_WAIT)
            h.number = HAS(3) ? (int)a[3].u : -1;
        else
            h.filter = id_of(a[3].u);
        if ((kind == PROCESS || kind == CROSSHAIR) && HAS(4))
            h.number = (int)a[4].u;
    } else if (kind == CONTROL_DOWN || kind == CONTROL_UP || kind == MOUSEOVER) {
        if (HAS(2)) h.number = a[2].u;
    } else if (kind == DIALOG_TOPIC || kind == QUEST_STAGE) {
        if (!a[2].u) return 1;
        h.filter = id_of(a[2].u);
        if (kind == QUEST_STAGE) h.number = a[3].u;
    } else if (kind == GROUP || kind == ACTION) {
        h.filter = id_of(a[2].u);
        h.number = (int)a[3].u;
    } else if (kind == CRITICAL) {
        // XMarker is used as a wildcard for an omitted target or source.
        if (is_actor(a[2].u))
            h.filter = FORM_ID(a[2].u);
        if (a[3].u && FORM_TYPE(a[3].u) >= 58 && FORM_TYPE(a[3].u) <= 64)
            h.source = FORM_ID(a[3].u);
        h.weapon = id_of(a[4].u);
    }
    pthread_mutex_lock(&vmu);
    int *count = &nvhandlers[kind], i = 0;
    for (; i < *count; i++)
        if (!memcmp(&vh[kind][i], &h, sizeof h))
            break;
    if (a[!johnny].u) {
        if (i == *count && i < 128)
            vh[kind][(*count)++] = h;
        *r = i < *count;
    } else if (i < *count) {
        vh[kind][i] = vh[kind][--*count];
        *r = 1;
    }
    if (*count) atomic_fetch_or(&listeners, 1u << kind);
    else atomic_fetch_and(&listeners, ~(1u << kind));
    pthread_mutex_unlock(&vmu);
    return 1;
}
#define V_HANDLER(fn, k, n)                                                                                            \
    static int fn(const FMECall *c, double *r) {                                                                       \
        return vregister(c, r, k, n);                                                                                  \
    }
V_HANDLER(c_crosshair_event, CROSSHAIR, 5)
V_HANDLER(c_complete, COMPLETE, 4)
V_HANDLER(c_stop_quest, STOP, 4)
V_HANDLER(c_add_perk, PERK_ADD, 4)
V_HANDLER(c_remove_perk, PERK_REMOVE, 4)
V_HANDLER(c_player_av, PLAYER_AV, 4)
V_HANDLER(c_proc_level, PROCESS, 5)
V_HANDLER(c_anim_action, ACTION, 4)
V_HANDLER(c_play_group, GROUP, 4)
V_HANDLER(c_on_ragdoll, RAGDOLL, 2)
V_HANDLER(c_on_crit, CRITICAL, 5)
V_HANDLER(c_on_topic, DIALOG_TOPIC, 3)
V_HANDLER(c_on_stage, QUEST_STAGE, 5)
V_HANDLER(c_on_note, NOTE_ADDED, 2)
V_HANDLER(c_control_down, CONTROL_DOWN, 3)
V_HANDLER(c_control_up, CONTROL_UP, 3)
V_HANDLER(c_mouseover, MOUSEOVER, 3)
V_HANDLER(c_ui_delta, UI_DELTA, 4)
V_HANDLER(c_sleep_wait, SLEEP_WAIT, 4)
V_HANDLER(c_settings_update, SETTINGS_UPDATE, 3)
#undef V_HANDLER
static Val vform(uint32_t f) {
    return (Val){.type = V_FORM, .form = id_of(f)};
}
static Val vnum(double n) {
    return (Val){.type = V_NUM, .n = n};
}
static void vqueue(enum VEvent k, uint32_t self, uint32_t filter, int number, int n, Val a, Val b, Val d) {
    pthread_mutex_lock(&vmu);
    for (int i = 0; i < nvhandlers[k] && npending < 512; i++) {
        VHandler h = vh[k][i];
        if (h.filter && h.filter != id_of(filter))
            continue;
        if (h.number != -1 && h.number != number)
            continue;
        if (k == CRITICAL && ((h.source && h.source != a.form) || (h.weapon && h.weapon != b.form)))
            continue;
        VCall *q = &pending[npending++];
        *q = (VCall){h.script, id_of(self), n, {a, b, d}};
        if (k == PLAYER_AV && !(h.flags & 1)) {
            q->args[1].n = floor(b.n);
            q->args[2].n = floor(d.n);
        }
    }
    pthread_mutex_unlock(&vmu);
}
double fme_call_script_vals(uint32_t, uint32_t, uint32_t, const Val *, int);
static void vnv_dispatch(void) {
    pthread_mutex_lock(&vmu);
    int count = npending;
    VCall *batch = count ? malloc(count * sizeof *batch) : NULL;
    if (batch) {
        memcpy(batch, pending, count * sizeof *batch);
        npending = 0;
    }
    pthread_mutex_unlock(&vmu);
    if (!batch)
        return;
    for (int i = 0; i < count; i++) {
        VCall *q = batch + i;
        uint32_t self = q->self ? fx->lookup_form(q->self) : 0;
        if (q->self && !self)
            continue;
        fme_call_script_vals(0, q->script, self, q->args, q->count);
    }
    free(batch);
}
void fme_quest_event(uint32_t quest, int complete) {
    if (!(atomic_load(&listeners) & (1u << (complete ? COMPLETE : STOP)))) return;
    if (quest && FORM_TYPE(quest) == 71)
        vqueue(complete ? COMPLETE : STOP, 0, quest, -1, 1, vform(quest), vnum(0), vnum(0));
}
void fme_perk_event(uint32_t actor, uint32_t perk, int rank) {
    if (!(atomic_load(&listeners) & (1u << (rank < 0 ? PERK_REMOVE : PERK_ADD)))) return;
    if (is_actor(actor) && perk && FORM_TYPE(perk) == 86)
        vqueue(rank < 0 ? PERK_REMOVE : PERK_ADD, actor, perk, -1, rank < 0 ? 1 : 3, vform(perk), vnum(rank - 1),
               vnum(rank));
}
void fme_av_event(uint32_t bp) {
    if (!(atomic_load(&listeners) & (1u << PLAYER_AV))) return;
    uint32_t p = player();
    if (!p || rds32(bp + 8) != p + 0xa4)
        return;
    int av = rds32(bp + 12);
    float old = rdsf(bp + 16), value = rdsf(bp + 20);
    if (rds32(bp + 4) != 0x880847)
        value += old;
    if (floor(old) != floor(value))
        vqueue(PLAYER_AV, 0, 0, av, 3, vnum(av), vnum(old), vnum(value));
}
void fme_process_event(uint32_t actor, int next) {
    if (!(atomic_load(&listeners) & (1u << PROCESS))) return;
    if (!is_actor(actor))
        return;
    uint32_t proc = rds32(actor + 0x68);
    if (!proc)
        return;
    int old = rds32(proc + 0x28);
    if (old != next)
        vqueue(PROCESS, 0, actor, next, 3, vform(actor), vnum(old), vnum(next));
}
void fme_action_event(uint32_t actor, uint32_t action) {
    if (!(atomic_load(&listeners) & (1u << ACTION))) return;
    uint32_t proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    if (proc && action < 0x8000 && rds32(proc + 0x28) == 0 && rds16(proc + 0x2ec) != action)
        vqueue(ACTION, actor, actor, action, 1, vnum(action), vnum(0), vnum(0));
}
void fme_group_event(uint32_t data, uint32_t group) {
    if (!(atomic_load(&listeners) & (1u << GROUP))) return;
    uint32_t actor = data ? rds32(data + 4) : 0;
    if (!is_actor(actor) || group == 255 || (actor == player() && rds32(actor + 0x690) == data))
        return;
    vqueue(GROUP, actor, actor, group & 255, 1, vnum(group & 255), vnum(0), vnum(0));
}
void fme_ragdoll_event(uint32_t controller) {
    if (!(atomic_load(&listeners) & (1u << RAGDOLL))) return;
    uint32_t body = controller ? rds32(controller + 0x58) : 0, node = body ? rds32(body + 0x18) : 0;
    uint32_t actor = node && rds32(node) == 0x10a8f90 ? rds32(node + 0xcc) : 0;
    if (is_actor(actor))
        vqueue(RAGDOLL, actor, actor, -1, 0, vnum(0), vnum(0), vnum(0));
}
static void vnv_critical(uint32_t actor, uint32_t hit) {
    if (!(atomic_load(&listeners) & (1u << CRITICAL))) return;
    if (rds32(hit + 0x58) & 4)
        vqueue(CRITICAL, actor, actor, -1, 2, vform(rds32(hit)), vform(rds32(hit + 0x30)), vnum(0));
}

// name, what it returns (0 number, 1 form, 2 string, 3 array), parameter types (hex: the game's type IDs, +0x80
// optional), code

// VNV Extended: numeric traits on records in the loaded data handler.
static int form_kind(uint32_t f, unsigned type) {
    return ptr_ok(f) && FORM_TYPE(f) == type;
}
static uint32_t optional_base(const FMECall *c, uint32_t f) {
    if (!f && c) f = c->this_obj;
    if (!ptr_ok(f)) return 0;
    return FORM_TYPE(f) >= 0x3a && FORM_TYPE(f) <= 0x40 ? rds32(f + 0x20) : f;
}
// Sky maintains the target weather and the outgoing weather during a transition.
static int c_current_weather(const FMECall *c, double *r) {
    uint32_t sky = rds32(0x11dea20);
    ret_id(r, sky ? rds32(sky + 0x10) : 0);
    return 1;
}
static int c_outgoing_weather(const FMECall *c, double *r) {
    uint32_t sky = rds32(0x11dea20);
    ret_id(r, sky ? rds32(sky + 0x14) : 0);
    return 1;
}
static int c_weather_trait(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t w = a[0].u, i = a[1].u;
    if (!form_kind(w, 0x35) || i > 20) return 1;
    if (i < 4) *r = rds8(w + 0x64 + i) / 2550.;
    else if (i == 4) *r = rds8(w + 0xe0) / 255.;
    else if (i == 5) *r = rds8(w + 0xe3) / 1000.;
    else if (i <= 12) *r = rds8(w + 0xde + i) / 255.;
    else if (i == 13) *r = rds8(w + 0xeb);
    else if (i == 14) *r = 1000000 * rds8(w + 0xec) + 1000 * rds8(w + 0xed) + rds8(w + 0xee);
    else *r = rdsf(w + 0xf0 + 4 * (i - 15));
    return 1;
}
static int c_image_trait(const FMECall *c, double *r) {
    ARGS(3);
    unsigned i = a[1].u;
    if (form_kind(a[0].u, 0x53) && i < 33) {
        int color = (i >= 21 && i <= 23) || (i >= 29 && i <= 31);
        wrsf(a[0].u + 0x18 + i * 4, color ? a[2].f / 255.f : a[2].f);
    }
    return 1;
}
static int c_image_mod_trait(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t mod = a[0].u, i = a[1].u;
    float v = a[2].f;
    if (!form_kind(mod, 0x54) || i > 67 || !isfinite(v)) return 1;
    if (i < 3) {
        const unsigned off[] = {0x24, 0xec, 0xf0};
        wrsf(mod + off[i], v);
    } else if (i >= 64) {
        const unsigned off[] = {0x20, 0xe8, 0x100, 0x101};
        wrs8(mod + off[i - 64], (int)fmodf(v, 4) & 3);
    } else {
        // Update both the interpolator's current value and its first animation key.
        unsigned off, slot, component = 0;
        if (i < 47) {
            off = 0x114 + 0x18 * (i - 3);
            slot = 0x654 + 4 * (i - 3);
        } else if (i < 55) {
            off = 0x534 + 0x24 * ((i - 47) / 4);
            slot = 0x704 + 4 * ((i - 47) / 4);
            component = 4 * ((i - 47) % 4);
            v /= 255.f;
        } else {
            off = 0x57c + 0x18 * (i - 55);
            slot = 0x70c + 4 * (i - 55);
        }
        wrsf(mod + off + 12 + component, v);
        uint32_t key = rds32(mod + slot);
        if (ptr_ok(key)) wrsf(key + 4 + component, v);
    }
    return 1;
}
static int c_world_image(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x41) && (!a[1].u || form_kind(a[1].u, 0x53)))
        wrs32(a[0].u + 0x44, a[1].u);
    return 1;
}
static int c_global_read(const FMECall *c, double *r) {
    ARGS(1);
    if (form_kind(a[0].u, 6)) *r = rdsf(a[0].u + 0x24);
    return 1;
}
static int c_global_write(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t data = rds32(0x11c3f2c);
    if (!data || !a[0].s[0]) return 1;
    for (uint32_t n = data + 0xe8; n; n = rds32(n + 4)) {
        uint32_t f = rds32(n);
        uint32_t name = form_kind(f, 6) ? rds32(f + 0x18) : 0;
        if (name && !strcasecmp((const char *)gp(name), a[0].s)) {
            wrsf(f + 0x24, a[1].f);
            break;
        }
    }
    return 1;
}
static int c_set_karma(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = optional_base(c, a[1].u);
    if (form_kind(f, 42) || form_kind(f, 43)) wrsf(f + 0x44, (int32_t)a[0].u);
    return 1;
}
static int c_voice_type(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = optional_base(c, a[0].u);
    if (form_kind(f, 42) || form_kind(f, 43)) ret_id(r, rds32(f + 0x50));
    return 1;
}
static int c_creature_damage(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = optional_base(c, a[1].u);
    int damage = (int)a[0].u;
    if (form_kind(f, 43)) wrs16(f + 0x110, damage < 0 ? 0 : damage > 65535 ? 65535 : damage);
    return 1;
}
static int c_hc_threshold(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[0].u;
    if (form_kind(f, 0x5a) || (ptr_ok(f) && FORM_TYPE(f) >= 0x76 && FORM_TYPE(f) <= 0x78))
        wrs32(f + 0x18, a[1].u);
    return 1;
}
static int c_set_perk_flag(const FMECall *c, double *r) {
    ARGS(3);
    const unsigned fields[] = {0x38, 0x3b, 0x3c};
    if (form_kind(a[0].u, 0x56) && a[1].u < 3) wrs8(a[0].u + fields[a[1].u], !!a[2].u);
    return 1;
}
static int c_set_perk_level(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x56)) wrs8(a[0].u + 0x39, a[1].u);
    return 1;
}
static int c_get_perk_level(const FMECall *c, double *r) {
    ARGS(1);
    if (form_kind(a[0].u, 0x56)) *r = rds8(a[0].u + 0x39);
    return 1;
}
static int c_cell_flag(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t f = a[0].u, bit = a[1].u;
    if (!form_kind(f, 0x39) || bit > 16) return 1;
    uint32_t addr = f + (bit < 8 ? 0x24 : 0xdc);
    unsigned mask = 1u << (bit < 8 ? bit : bit - 8);
    unsigned flags = bit < 8 ? rds8(addr) : rds32(addr);
    flags = a[2].u ? flags | mask : flags & ~mask;
    if (bit < 8) wrs8(addr, flags);
    else wrs32(addr, flags);
    return 1;
}
static int c_message_flags(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x62) && a[1].u < 4) wrs8(a[0].u + 0x38, a[1].u);
    return 1;
}
static int c_set_message_time(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x62)) wrs32(a[0].u + 0x3c, a[1].u);
    return 1;
}
static int c_challenge_type(const FMECall *c, double *r) {
    ARGS(1);
    if (form_kind(a[0].u, 0x71)) *r = rds32(a[0].u + 0x54);
    return 1;
}
static int c_challenge_interval(const FMECall *c, double *r) {
    ARGS(1);
    if (form_kind(a[0].u, 0x71)) *r = rds32(a[0].u + 0x60);
    return 1;
}
static int c_set_challenge_interval(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x71)) wrs32(a[0].u + 0x60, a[1].u);
    return 1;
}
static int c_recipe_category(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 0x6a) && form_kind(a[1].u, 0x6b)) {
        wrs32(a[0].u + 0x58, a[1].u);
        wrs32(a[0].u + 0x30, FORM_ID(a[1].u));
    }
    return 1;
}
static int c_recipe_outputs(const FMECall *c, double *r) {
    ARGS(1);
    if (!form_kind(a[0].u, 0x6a)) return 1;
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    for (uint32_t node = a[0].u + 0x44; node; node = rds32(node + 4)) {
        uint32_t item = rds32(node);
        if (!item || !rds32(item + 4)) continue;
        Val v = vform(rds32(item + 4));
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
static int c_weapon_item_mod(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t slot = a[1].u - 1;
    if (form_kind(a[0].u, 0x28) && slot < 3 && (!a[2].u || form_kind(a[2].u, 0x67)))
        wrs32(a[0].u + 0x350 + 4 * slot, a[2].u);
    return 1;
}
static int c_container_respawn(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = optional_base(c, a[1].u);
    if (form_kind(f, 0x1b)) wrs8(f + 0x98, (rds8(f + 0x98) & ~2) | (!!a[0].u << 1));
    return 1;
}
static int c_armor_addon(const FMECall *c, double *r) {
    ARGS(1);
    *r = form_kind(a[0].u, 0x60);
    return 1;
}
static int c_delay_elapsed(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t script = form_kind(a[0].u, 71) ? rds32(a[0].u + 0x1c) : 0;
    if (form_kind(script, 0x11)) wrsf(script + 0x38, a[1].f);
    return 1;
}

// The first tList node is embedded in its owner. Only the tail nodes and
// owned payloads may be released through the game's heap.
static int vlist_prepend(uint32_t head, uint32_t data) {
    if (rds32(head)) {
        uint32_t next = fx->alloc(8);
        if (!next) return 0;
        wrs32(next, rds32(head));
        wrs32(next + 4, rds32(head + 4));
        wrs32(head + 4, next);
    }
    wrs32(head, data);
    return 1;
}
static void vlist_free(uint32_t addr) {
    if (!addr) return;
    // Game-owned tList nodes/entries loaded from plugins live in FalloutNV's FormHeap (< 0x40000000).
    // Release them through FormHeap_Free (0x00401030) when the guest runtime is active; use fx->free
    // for gheap allocations (>= 0x40000000) and unit-test fixtures (where fx->call is NULL).
    if (addr < 0x40000000u && fx && fx->call) {
        fx->call(0x00401030u, 1, &addr);
        return;
    }
    fx->free(addr);
}
static uint32_t vlist_erase(uint32_t prev, uint32_t node) {
    uint32_t next = rds32(node + 4);
    vlist_free(rds32(node));
    if (prev) {
        wrs32(prev + 4, next);
        vlist_free(node);
        return next;
    }
    wrs32(node, next ? rds32(next) : 0);
    wrs32(node + 4, next ? rds32(next + 4) : 0);
    if (next) vlist_free(next);
    return next ? node : 0;
}
static int base_items(const FMECall *c, double *r, int change) {
    ARGS(change ? 3 : 2);
    uint32_t base = optional_base(c, a[change ? 2 : 1].u);
    uint32_t list = form_kind(base, 27) ? base + 0x34 :
        (form_kind(base, 42) || form_kind(base, 43)) ? base + 0x68 : 0;
    if (!list || !a[0].u || (change && (int32_t)a[1].u <= 0)) return 1;
    uint32_t prev = 0;
    for (uint32_t n = list; n; prev = n, n = rds32(n + 4)) {
        uint32_t entry = rds32(n);
        if (!entry || rds32(entry + 4) != a[0].u) continue;
        int64_t count = (int32_t)rds32(entry);
        if (!change) *r = count;
        else {
            count += change * (int32_t)a[1].u;
            if (count <= 0) vlist_erase(prev, n);
            else if (count <= INT32_MAX) wrs32(entry, count);
        }
        return 1;
    }
    if (change > 0) {
        uint32_t entry = fx->alloc(12);
        if (!entry) return 1;
        wrs32(entry, a[1].u);
        wrs32(entry + 4, a[0].u);
        wrs32(entry + 8, 0);
        if (!vlist_prepend(list, entry)) fx->free(entry);
    }
    return 1;
}
static int c_basecount(const FMECall *c, double *r) { return base_items(c, r, 0); }
static int c_baseadd(const FMECall *c, double *r) { return base_items(c, r, 1); }
static int c_baseremove(const FMECall *c, double *r) { return base_items(c, r, -1); }
static int base_rank(const FMECall *c, double *r, int set) {
    ARGS(2 + set);
    uint32_t f = optional_base(c, a[1 + set].u);
    int rank = (int)a[1].u;
    if (!set) *r = -1;
    if ((!form_kind(f, 42) && !form_kind(f, 43)) || !form_kind(a[0].u, 8)) return 1;
    for (uint32_t n = f + 0x5c; n; n = rds32(n + 4)) {
        uint32_t entry = rds32(n);
        if (!entry || rds32(entry) != a[0].u) continue;
        if (set) wrs8(entry + 4, rank < -1 ? -1 : rank);
        else *r = (int8_t)rds8(entry + 4);
        return 1;
    }
    if (set && rank >= 0) {
        uint32_t entry = fx->alloc(8);
        if (entry) {
            wrs32(entry, a[0].u);
            wrs32(entry + 4, rank & 255);
            if (!vlist_prepend(f + 0x5c, entry)) fx->free(entry);
        }
    }
    return 1;
}
static int c_base_rank(const FMECall *c, double *r) { return base_rank(c, r, 0); }
static int c_set_rank(const FMECall *c, double *r) { return base_rank(c, r, 1); }
static int c_toggle_model(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t f = optional_base(c, a[2].u), prev = 0;
    if (!form_kind(f, 43) || !*a[0].s) return 1;
    for (uint32_t n = f + 0x118; n; prev = n, n = rds32(n + 4)) {
        uint32_t path = rds32(n);
        if (!path || strcasecmp((const char *)gp(path), a[0].s)) continue;
        if (!a[1].u) {
            vlist_erase(prev, n);
            *r = 1;
        }
        return 1;
    }
    if (a[1].u) {
        size_t len = strlen(a[0].s) + 1;
        uint32_t path = fx->alloc(len);
        if (path) {
            memcpy(gp(path), a[0].s, len);
            if (vlist_prepend(f + 0x118, path)) *r = 1;
            else fx->free(path);
        }
    }
    return 1;
}
static uint32_t level_head(uint32_t f) {
    return form_kind(f, 0x2c) || form_kind(f, 0x2d) || form_kind(f, 0x34) ? f + 0x34 : 0;
}
static int level_contains(uint32_t f, uint32_t target, uint32_t *path, unsigned depth, unsigned *budget) {
    if (depth == 64) return 0;
    for (unsigned i = 0; i < depth; i++) if (path[i] == f) return 0;
    path[depth] = f;
    for (uint32_t n = level_head(f); n && *budget; n = rds32(n + 4)) {
        --*budget;
        uint32_t entry = rds32(n), item = entry ? rds32(entry) : 0;
        if (item && (item == target || level_contains(item, target, path, depth + 1, budget))) return 1;
    }
    return 0;
}
static int c_level_has(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t path[64];
    unsigned budget = 65536;
    *r = level_contains(a[0].u, a[1].u, path, 0, &budget);
    return 1;
}
static int level_edit(const FMECall *c, double *r, int replace) {
    ARGS(2 + replace);
    if (!a[1].u || (replace && !a[2].u)) return 1;
    uint32_t prev = 0, n = level_head(a[0].u);
    while (n) {
        uint32_t entry = rds32(n);
        if (entry && rds32(entry) == a[1].u) {
            if (replace) wrs32(entry, a[2].u);
            else {
                n = vlist_erase(prev, n);
                ++*r;
                continue;
            }
        }
        prev = n;
        n = rds32(n + 4);
    }
    return 1;
}
static int c_level_remove(const FMECall *c, double *r) { return level_edit(c, r, 0); }
static int c_level_replace(const FMECall *c, double *r) { return level_edit(c, r, 1); }
static int level_at(const FMECall *c, double *r, int argc) {
    ARGS(argc);
    unsigned i = 0;
    for (uint32_t n = level_head(a[0].u); n; n = rds32(n + 4)) {
        uint32_t entry = rds32(n);
        if (!entry) continue;
        if (argc > 1 && a[1].u == i) {
            if (argc == 3) wrs16(entry + 6, a[2].u);
            else *r = (int16_t)rds16(entry + 6);
            return 1;
        }
        i++;
    }
    if (argc == 1) *r = i;
    return 1;
}
static int c_level_count(const FMECall *c, double *r) { return level_at(c, r, 1); }
static int c_level_get(const FMECall *c, double *r) { return level_at(c, r, 2); }
static int c_level_set(const FMECall *c, double *r) { return level_at(c, r, 3); }
static void set_game_text(uint32_t bs, const char *text) {
    uint32_t args[] = {gstrdup(text), 0};
    if (args[0]) {
        fx->call_this(FNV_BSSTRING_SET, bs, 2, args);
        gfree(args[0]);
    }
}
static int c_set_objective(const FMECall *c, double *r) {
    ARGS(22);
    if (!form_kind(a[0].u, 71)) return 1;
    for (uint32_t n = a[0].u + 0x4c; n; n = rds32(n + 4)) {
        uint32_t obj = rds32(n);
        if (obj && rds32(obj + 4) == a[1].u) {
            char text[2048];
            fme_format(text, sizeof text, a[2].s, a + 3, given_args(a, 22) - 3);
            set_game_text(obj + 8, text);
            break;
        }
    }
    return 1;
}
static int c_ln_name(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = optional_base(c, a[1].u), fn = f ? fme_component(f, "TESFullName") : 0;
    if (fn) {
        uint32_t g = gstrdup(a[0].s);
        fx->call_this(FNV_SET_FULLNAME_ALT, fn, 1, &g);
        gfree(g);
    }
    return 1;
}
static int c_value_alt(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = optional_base(c, a[0].u), v = f ? fme_component(f, "TESValueForm") : 0;
    if (v) *r = (int32_t)rds32(v + 4);
    return 1;
}

static uint32_t ref_data(uint32_t ref, unsigned type) {
    uint32_t x = ref ? extra_of(ref + 0x44, type) : 0;
    return x ? rds32(x + 12) : 0;
}
static int c_marker_rep(const FMECall *c, double *r) {
    uint32_t m = ref_data(c->this_obj, 0x2c);
    ret_id(r, m ? rds32(m + 16) : 0);
    return 1;
}
static int c_set_marker_rep(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t m = ref_data(c->this_obj, 0x2c);
    if (m && (!a[0].u || form_kind(a[0].u, 0x68))) wrs32(m + 16, a[0].u);
    return 1;
}
static int c_marker_name(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t m = ref_data(c->this_obj, 0x2c);
    if (m) set_game_text(m + 4, a[0].s);
    return 1;
}
static int c_cell_changed(const FMECall *c, double *r) {
    *r = 0;
    uint32_t p = player(), cell = p ? rds32(p + 0x40) : 0;
    if (!cell) return 1;
    for (unsigned i = 0; i < 256; i++) {
        if (cells[i].cell && (cells[i].script != c->script || cells[i].self != c->this_obj)) continue;
        *r = cells[i].cell && cells[i].cell != cell;
        cells[i] = (typeof(cells[0])){c->script, c->this_obj, cell};
        break;
    }
    return 1;
}
static int c_merchant(const FMECall *c, double *r) {
    ret_id(r, ref_data(c->this_obj, 0x3c));
    return 1;
}
static int c_followers(const FMECall *c, double *r) {
    uint32_t id = 0;
    for (uint32_t n = ref_data(c->this_obj, 0x1d); n; n = rds32(n + 4)) {
        if (!rds32(n)) continue;
        if (!id) id = fme_arr_new(ARR_ARRAY, mod2(c));
        Val v = vform(rds32(n));
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
static int c_owner_temp(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t owner = optional_base(c, HAS(0) ? a[0].u : player());
    if (!form_kind(owner, 8) && !form_kind(owner, 42) && !form_kind(owner, 43)) return 1;
    uint32_t list = form_kind(a[1].u, 57) ? a[1].u + 0x28 : c->this_obj ? c->this_obj + 0x44 : 0;
    if (list) {
        fx->call_this(0x419700, list, 1, &owner);
        *r = 1;
    }
    return 1;
}
static uint32_t new_extra(uint32_t ref, uint8_t type, uint32_t vtable, uint32_t data) {
    uint32_t x = fx->alloc(16);
    if (!x) return 0;
    wrs32(x, vtable);
    wrs32(x + 4, type);
    wrs32(x + 8, 0);
    wrs32(x + 12, data);
    fx->call_this(0x40ff60, ref + 0x44, 1, &x);
    return x;
}
static int c_link_ref(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = c->this_obj, link = a[0].u;
    if (!f || link == f) return 1;
    uint32_t x = extra_of(f + 0x44, 0x51);
    if (x && !link) fx->call_this(0x410020, f + 0x44, 2, (uint32_t[]){x, 1});
    else if (x) wrs32(x + 12, link);
    else if (link) new_extra(f, 0x51, 0x1015cc0, link);
    return 1;
}
static int c_locked_out(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[1].u ? a[1].u : c->this_obj, state = a[0].u;
    if (!f || state > 2) return 1;
    uint32_t base = rds32(f + 0x20), flag = 0x1000;
    if (form_kind(base, 0x17)) {
        uint32_t x = extra_of(f + 0x44, 0x50);
        if (!x && state) x = new_extra(f, 0x50, 0x1015190, rds8(base + 0xa4) << 8);
        if (!x) return 1;
        wrs8(x + 12, state);
        flag = 0x80000000;
    } else {
        uint32_t lock = ref_data(f, 0x2a);
        if (!lock && form_kind(base, 0x1c)) {
            uint32_t tele = ref_data(f, 0x2b), other = tele ? rds32(tele) : 0;
            if (other && (lock = ref_data(other, 0x2a))) f = other;
        }
        if (!lock && state) {
            lock = fx->alloc(20);
            if (!lock) return 1;
            memset(gp(lock), 0, 20);
            if (!new_extra(f, 0x2a, 0x101589c, lock)) {
                fx->free(lock);
                return 1;
            }
        }
        if (!lock) return 1;
        wrs32(lock + 12, state);
    }
    fx->call_this(rds32(rds32(f) + 0x48), f, 1, &flag);
    return 1;
}
static int c_active_menu(const FMECall *c, double *r) {
    uint32_t im = rds32(0x11d8a80);
    *r = 0;
    if (!im || rds8(im + 12) < 2) return 1;
    uint32_t active = rds32(im + 0xd0);
    if (active) *r = rds32(active + 0x20);
    else {
        *r = top_menu_id(im);
        if (*r == 1) {
            static const unsigned tabs[] = {1002, 1023, 1003, 1035, 1061};
            *r = 0;
            for (unsigned i = 0; i < 5; i++) if (rds8(0x11f3479 + tabs[i] - 1002)) {
                *r = tabs[i];
                break;
            }
        }
    }
    return 1;
}
static int c_enable_parent(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = c->this_obj, parent = a[0].u;
    if (f && parent != f) {
        fx->call_this(0x56aa10, f, 1, &parent);
        if (parent) fx->call_this(0x41dcd0, parent + 0x44, 1, &f);
    }
    return 1;
}
// VUI+ declares a custom string trait, then fills it through SetUIStringAlt.
static int c_inject_component(const FMECall *c, double *r) {
    ARGS(22);
    char xml[2048], path[1024];
    fme_format(xml, sizeof xml, a[1].s, a + 2, given_args(a, 22) - 2);
    char *start = strchr(xml, '<'), *end = start ? strchr(start, '>') : NULL;
    if (!end || start[1] != '_' || end - start > 200) return 1;
    *end = 0;
    char *close = strstr(end + 1, "</");
    if (!close || strncmp(close + 2, start + 1, strlen(start + 1)) || close[1 + strlen(start)] != '>') return 1;
    *close = 0;
    snprintf(path, sizeof path, "%s/%s", a[0].s, start + 1);
    *r = fme_ui_put_string(path, end + 1);
    return 1;
}
#include <fnmatch.h>
static int list_folder(const FMECall *c, double *r, int folders) {
    ARGS(2);
    char path[1800];
    if (strstr(a[0].s, "..") || !*rt_game_dir) return 1;
    snprintf(path, sizeof path, "%s/Data/%s", rt_game_dir, a[0].s);
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
    DIR *dir = opendir(path);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    if (!dir) return 1;
    const char *mask = a[1].s[0] ? a[1].s : "*";
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char *name = entry->d_name;
        if (*name == '.' || fnmatch(mask, name, FNM_CASEFOLD)) continue;
        char full[2200];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", path, name);
        if (stat(full, &st) || (S_ISDIR(st.st_mode) != 0) != folders) continue;
        Val v = {.type = V_STR, .s = name};
        fme_arr_push(id, &v);
    }
    closedir(dir);
    return 1;
}
static int c_files_in_folder(const FMECall *c, double *r) { return list_folder(c, r, 0); }
static int c_folders_in_folder(const FMECall *c, double *r) { return list_folder(c, r, 1); }
static int read_section(const FMECall *c, double *r, int names) {
    ARGS(names ? 1 : 3);
    char file[512];
    snprintf(file, sizeof file, "%s", a[names ? 0 : 1].s);
    for (char *p = file; *p; p++) if (*p == '\\') *p = '/';
    // The keyword runner uses ..\KEYWORDS relative to Data\Config.
    int sibling = !strncmp(file, "../", 3);
    char *rel = file + (sibling ? 3 : 0);
    if (*rel == '/' || strstr(rel, "..")) return 1;
    if (!*file) {
        ini_arg(c, "x:y", NULL, 0, file, sizeof file);
    } else ini_load(file);
    uint32_t id = fme_arr_new(names ? ARR_ARRAY : ARR_STRINGMAP, mod2(c));
    for (int i = 0; i < nini; i++) {
        if (names) {
            if (strcasecmp(ini[i].file, file)) continue;
            int j = 0;
            while (j < i && (strcasecmp(ini[j].file, file) || strcasecmp(ini[j].sec, ini[i].sec))) j++;
            if (j == i) fme_arr_push(id, &(Val){.type = V_STR, .s = ini[i].sec});
            continue;
        }
        IniVal *v = &ini[i];
        if (strcasecmp(v->file, file) || strcasecmp(v->sec, a[0].s) || !v->val[0]) continue;
        Val key = {.type = V_STR, .s = v->key};
        Val value = a[2].u ? vnum(strtod(v->val, NULL)) : (Val){.type = V_STR, .s = v->val};
        fme_arr_set(id, &key, &value);
    }
    *r = id;
    return 1;
}
static int c_ini_section(const FMECall *c, double *r) { return read_section(c, r, 0); }
static int c_ini_names(const FMECall *c, double *r) { return read_section(c, r, 1); }
typedef struct Keyword {
    struct Keyword *next;
    char *name;
    uint32_t *ids;
    size_t count, cap;
} Keyword;
static Keyword *keywords;
static Keyword *keyword_find(const char *name, int create) {
    if (!*name) return NULL;
    for (Keyword *k = keywords; k; k = k->next) if (!strcasecmp(name, k->name)) return k;
    if (!create) return NULL;
    Keyword *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    k->name = strdup(name);
    if (!k->name) { free(k); return NULL; }
    k->next = keywords;
    return keywords = k;
}
static int keyword_contains(Keyword *k, uint32_t id) {
    if (k && id) for (size_t i = 0; i < k->count; i++) if (k->ids[i] == id) return 1;
    return 0;
}
static void assign_keyword(Keyword *k, uint32_t f, unsigned depth, unsigned *budget) {
    if (!k || !ptr_ok(f) || depth >= 32 || !*budget) return;
    --*budget;
    if (form_kind(f, 85)) {
        for (uint32_t n = f + 0x18; n && *budget; n = rds32(n + 4))
            assign_keyword(k, rds32(n), depth + 1, budget);
        return;
    }
    uint32_t id = id_of(optional_base(NULL, f));
    if (!id || keyword_contains(k, id)) return;
    if (k->count == k->cap) {
        size_t cap = k->cap ? 2 * k->cap : 16;
        uint32_t *ids = realloc(k->ids, cap * sizeof *ids);
        if (!ids) return;
        k->cap = cap;
        k->ids = ids;
    }
    k->ids[k->count++] = id;
}
static int c_assign_keyword(const FMECall *c, double *r) {
    ARGS(2);
    unsigned budget = 65536;
    assign_keyword(keyword_find(a[1].s, 1), a[0].u, 0, &budget);
    return 1;
}
static int c_has_keyword(const FMECall *c, double *r) {
    ARGS(2);
    *r = a[0].u && keyword_contains(keyword_find(a[1].s, 0), id_of(optional_base(c, a[0].u)));
    return 1;
}
static int c_keyword_forms(const FMECall *c, double *r) {
    ARGS(1);
    Keyword *k = keyword_find(a[0].s, 0);
    uint32_t arr = fme_arr_new(ARR_ARRAY, mod2(c));
    for (size_t i = 0; k && i < k->count; i++) {
        Val v = {.type = V_FORM, .form = k->ids[i]};
        fme_arr_push(arr, &v);
    }
    *r = arr;
    return 1;
}
// Havok world objects identify their collision owner via a property on the body.
// Walk its parent nodes to the BSFadeNode carrying the placed reference.
static int contact_match(uint32_t body, uint32_t target) {
    if (!ptr_ok(body)) return 0;
    uint32_t props = rds32(body + 0x78), count = rds32(body + 0x7c);
    if (!ptr_ok(props) || count > 1024) return 0;
    for (unsigned i = 0; i < count; i++, props += 16) {
        uint32_t type = rds32(props), obj = rds32(props + 8);
        if (type == 0x1267b70 && ptr_ok(obj)) obj = rds32(obj + 8);
        else if (type != 0x11f4280) continue;
        for (int d = 0; ptr_ok(obj) && d < 64; d++, obj = rds32(obj + 0x18)) {
            if (rds32(obj) != 0x10a8f90) continue;
            uint32_t ref = rds32(obj + 0xcc);
            if (ref && ref == target) return 1;
            if (ref && form_kind(target, 85))
                for (uint32_t n = target + 0x18; n; n = rds32(n + 4)) if (rds32(n) == ref) return 1;
        }
    }
    return 0;
}
static int body_contacts(uint32_t body, uint32_t target) {
    if (!ptr_ok(body)) return 0;
    if (rds32(body) == 0x10ce15c) {
        uint32_t items = rds32(body + 0x160), count = rds32(body + 0x164);
        for (unsigned i = 0; ptr_ok(items) && i < count && i < 4096; i++) {
            uint32_t cd = rds32(items + 4 * i);
            if (cd && contact_match(cd - 16, target)) return 1;
        }
    } else if (rds8(body + 0x28) == 1) {
        uint32_t items = rds32(body + 0xac), count = rds16(body + 0xb0);
        for (unsigned i = 0; ptr_ok(items) && i < count && i < 4096; i++)
            if (contact_match(rds32(items + 0x30 * i + 8), target)) return 1;
        items = rds32(body + 0xb4);
        count = rds32(body + 0xb8);
        for (unsigned i = 0; ptr_ok(items) && i < count && i < 4096; i++) {
            uint32_t inst = rds32(items + 4 * i);
            if (ptr_ok(inst) && contact_match(rds32(inst + 0x14), target)) return 1;
        }
    }
    return 0;
}
static int node_contacts(uint32_t node, uint32_t target, unsigned depth) {
    if (!ptr_ok(node) || depth >= 24) return 0;
    uint32_t collision = rds32(node + 0x1c), obj = ptr_ok(collision) ? rds32(collision + 16) : 0;
    if (ptr_ok(obj) && body_contacts(rds32(obj + 8), target)) return 1;
    uint32_t count, children = ni_children_data(node, &count);
    for (unsigned i = 0; i < count && i < 256; i++)
        if (node_contacts(rds32(children + 4 * i), target, depth + 1)) return 1;
    return 0;
}
static uint32_t char_controller(uint32_t ref);
static int c_contact(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = c->this_obj, target = a[0].u;
    if (!f || !target) return 1;
    if (is_actor(f)) {
        uint32_t ctrl = char_controller(f);
        if (!ctrl) return 1;
        *r = !rds8(ctrl + 0x608) && contact_match(rds32(ctrl + 0x60c), target);
        uint32_t contacts = rds32(ctrl + 0x3b4), count = rds32(ctrl + 0x3b8);
        for (unsigned i = 0; !*r && ptr_ok(contacts) && i < count && i < 4096; i++)
            *r = contact_match(rds32(contacts + i * 4), target);
    } else {
        uint32_t rs = rds32(f + 0x64), phantom = ptr_ok(rs) ? rds32(rs + 0x18) : 0;
        *r = (ptr_ok(phantom) && rds32(phantom) == 0x10305dc && body_contacts(rds32(phantom + 8), target))
             || node_contacts(nif_root(f), target, 0);
    }
    return 1;
}
static int c_menu_target(const FMECall *c, double *r) {
    ARGS(1);
    static const struct { unsigned id, addr, offset; } menus[] = {
        {1008, 0x11d93f8, 0x74}, {1009, 0x11d9510, 0x80}, {1053, 0x11d8fa4, 0x80},
        {1075, 0x11d92b8, 0x68}, {1077, 0x11d8e90, 0x60}};
    for (unsigned i = 0; i < sizeof menus / sizeof *menus; i++) if (menus[i].id == a[0].u) {
        uint32_t m = rds32(menus[i].addr);
        if (m) ret_id(r, rds32(m + menus[i].offset));
    }
    return 1;
}
static int c_recipe_selection(const FMECall *c, double *r) {
    ret_id(r, rds32(0x11d8e90) ? rds32(0x11d8e94) : 0);
    return 1;
}
static int c_pip_mode(const FMECall *c, double *r) {
    uint32_t im = rds32(0x11d8a80);
    *r = im ? rds32(im + 0x4bc) : 0;
    return 1;
}
static int c_poisoned(const FMECall *c, double *r) {
    *r = 0;
    if (!is_actor(c->this_obj)) return 1;
    uint32_t t = c->this_obj + 0x94;
    for (uint32_t n = fx->call_this(rds32(rds32(t) + 8), t, 0, NULL); n; n = rds32(n + 4)) {
        if (rds32(n) && rds32(rds32(n) + 0x2c) == 5) {
            *r = 1;
            break;
        }
    }
    return 1;
}
static int c_debug_mode(const FMECall *c, double *r) {
    ARGS(1);
    static const unsigned addr[] = {0x11e07ba, 0x11f1220, 0x11a4880, 0x11c3c0d, 0x11cae44};
    *r = a[0].u < 5 && rds8(addr[a[0].u]);
    return 1;
}
static int c_combat_pc(const FMECall *c, double *r) {
    uint32_t p = player();
    *r = p && rds8(p + 0xdf0) && !rds8(p + 0xdf1);
    return 1;
}
static int c_compass_hostile(const FMECall *c, double *r) {
    *r = 0;
    for (uint32_t n = player() ? rds32(player() + 0xd48) : 0; n; n = rds32(n + 4)) {
        uint32_t target = rds32(n);
        if (target && rds32(target) == c->this_obj && rds8(target + 4)) {
            *r = 1;
            break;
        }
    }
    return 1;
}
static int c_attacking(const FMECall *c, double *r) {
    uint32_t proc = is_actor(c->this_obj) ? rds32(c->this_obj + 0x68) : 0;
    unsigned action = proc && !rds32(proc + 0x28) ? rds16(proc + 0x2ec) : 0;
    *r = action >= 2 && action <= 5;
    return 1;
}
static uint32_t char_controller(uint32_t ref) {
    uint32_t proc = is_actor(ref) ? rds32(ref + 0x68) : 0;
    return proc && rds32(proc + 0x28) <= 1 ? rds32(proc + 0x138) : 0;
}
static int c_tilt(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ctrl = char_controller(c->this_obj);
    int axis = a[0].s[0] - 'X';
    if (ctrl && (axis == 0 || axis == 1)) wrsf(ctrl + 0x550 + axis * 4, a[1].f * (M_PI / 180.));
    return 1;
}
static int c_ground(const FMECall *c, double *r) {
    static const uint8_t material[32] = {0,7,1,3,2,4,6,6,8,5,0,4,5,4,4,4,9,9,1,0,4,4,9,9,3,9,4,4,9,9,5,5};
    uint32_t ctrl = char_controller(c->this_obj);
    unsigned index = ctrl && !(rds8(ctrl + 0x3f0) & 2) ? rds32(ctrl + 0x434) : 32;
    *r = index < 32 ? material[index] : -1;
    return 1;
}
static int c_get_run(const FMECall *c, double *r) {
    *r = player() && rds8(player() + 0x651);
    return 1;
}
static int c_set_run(const FMECall *c, double *r) {
    ARGS(2);
    if (player() && (int)a[0].u >= 0) {
        wrs8(player() + 0x651, !!a[0].u);
        *r = 1;
    }
    return 1;
}
static int c_clamped_av(const FMECall *c, double *r) {
    ARGS(1);
    if (is_actor(c->this_obj) && a[0].u < 77) {
        fx->call_this(0x66ef50, c->this_obj + 0xa4, 1, &a[0].u);
        *r = fpop(c);
    }
    return 1;
}
static int c_lerp(const FMECall *c, double *r) {
    ARGS(3);
    *r = a[0].f + (a[1].f - a[0].f) * a[2].f;
    return 1;
}
static int c_aux_array(const FMECall *c, double *r) {
    ARGS(2);
    Aux *v = aux_find(c, a[0].s, aux_owner(c, &a[1]), 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    for (int i = 0; v && i < v->n; i++) {
        AuxVal x = v->v[i];
        Val item = vnum(x.n);
        if (x.type == AUX_REF) item = (Val){.type = V_FORM, .form = (uint32_t)x.n};
        if (x.type == AUX_STR) item = (Val){.type = V_STR, .s = x.s};
        fme_arr_push(id, &item);
    }
    *r = id;
    return 1;
}

void fme_vnv_dialog(uint32_t info, uint32_t speaker) {
    if (!(atomic_load(&listeners) & (1u << DIALOG_TOPIC)) || !form_kind(info, 70)) return;
    uint32_t topic = rds32(info + 0x50);
    vqueue(DIALOG_TOPIC, speaker, info, -1, 1, vform(info), vnum(0), vnum(0));
    if (topic) vqueue(DIALOG_TOPIC, speaker, topic, -1, 1, vform(topic), vnum(0), vnum(0));
}
void fme_vnv_stage(uint32_t quest, uint32_t stage) {
    if ((atomic_load(&listeners) & (1u << QUEST_STAGE)) && form_kind(quest, 71) && stage)
        vqueue(QUEST_STAGE, 0, quest, rds8(stage), 2, vform(quest), vnum(rds8(stage)), vnum(0));
}
void fme_vnv_note(uint32_t note) {
    if ((atomic_load(&listeners) & (1u << NOTE_ADDED)) && form_kind(note, 49))
        vqueue(NOTE_ADDED, 0, 0, -1, 1, vform(note), vnum(0), vnum(0));
}
// Keep overrides outside the original records. TESDescription::Get returns
// a guest string. The hook must never hand the game a host pointer.
static struct { uint32_t desc, text; } descriptions[1024];
static unsigned ndesc;
static uint32_t muted_messages[512];
static unsigned nmuted;
static void vnv_clear_records(void) {
    while (ndesc) fx->free(descriptions[--ndesc].text);
    nmuted = 0;
}
uint32_t fme_description_text(uint32_t desc) {
    for (unsigned i = 0; i < ndesc; i++) if (descriptions[i].desc == desc) return descriptions[i].text;
    return 0;
}
static uint32_t description_component(uint32_t f) {
    if (!ptr_ok(f)) return 0;
    if (FORM_TYPE(f) == 49) return rds8(f + 0x7c) == 1 ? rds32(f + 0x6c) : 0;
    return fme_component(f, "TESDescription");
}
static int c_form_desc(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u, text = 0, desc = description_component(f);
    if (form_kind(f, 75)) text = rds32(f + 0x38);
    else if (desc) {
        text = fme_description_text(desc);
        if (!text) {
            uint32_t args[] = {f, form_kind(f, 49) ? 0x4d414e54u : 0x43534544u};
            text = fx->call_this(0x482e90, desc, 2, args);
        }
    }
    *r = fme_str_new(ptr_ok(text) ? (char *)gp(text) : "", mod2(c));
    return 1;
}
static int c_set_description(const FMECall *c, double *r) {
    ARGS(22);
    uint32_t desc = description_component(a[0].u);
    if (!desc) return 1;
    char text[4096];
    fme_format(text, sizeof text, a[1].s, a + 2, given_args(a, 22) - 2);
    unsigned i = 0;
    while (i < ndesc && descriptions[i].desc != desc) i++;
    if (!*text) {
        if (i < ndesc) {
            fx->free(descriptions[i].text);
            descriptions[i] = descriptions[--ndesc];
        }
    } else {
        if (i == sizeof descriptions / sizeof *descriptions) return 1;
        size_t len = strlen(text) + 1;
        uint32_t g = fx->alloc(len);
        if (!g) return 1;
        memcpy(gp(g), text, len);
        if (i < ndesc) fx->free(descriptions[i].text);
        else ndesc++;
        descriptions[i] = (typeof(descriptions[0])){desc, g};
    }
    *r = 1;
    return 1;
}
int fme_message_disabled(uint32_t f) {
    for (unsigned i = 0; i < nmuted; i++) if (muted_messages[i] == f) return 1;
    return 0;
}
static int c_disable_message(const FMECall *c, double *r) {
    ARGS(2);
    if (!form_kind(a[0].u, 0x62)) return 1;
    unsigned i = 0;
    while (i < nmuted && muted_messages[i] != a[0].u) i++;
    if (a[1].u && i == nmuted && nmuted < 512) muted_messages[nmuted++] = a[0].u;
    else if (!a[1].u && i < nmuted) muted_messages[i] = muted_messages[--nmuted];
    return 1;
}

int fme_stew_val(const FMECall *, double *);
int fme_read_json(const FMECall *, double *);
// Read the winning profile INIs once, after the game has loaded the plugin list.
// Hot hooks use the snapshot, never the filesystem or the script INI cache.
static const char *const stewie_path = "../NVSE/Plugins/nvse_stewie_tweaks.ini";
static int path_join_ci(char *out, size_t n, const char *base, const char *want) {
    DIR *d = opendir(base);
    if (!d) return 0;
    struct dirent *e;
    int ok = 0;
    while ((e = readdir(d))) {
        if (!strcasecmp(e->d_name, want)) {
            snprintf(out, n, "%s/%s", base, e->d_name);
            ok = 1;
            break;
        }
    }
    closedir(d);
    return ok;
}
static int data_file_exists(const char *rel) {
    char p[1700];
    snprintf(p, sizeof p, "%s/Data/%s", rt_game_dir, rel);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}
static int has_loose_shaders_dir(void) {
    char dir[1600];
    snprintf(dir, sizeof dir, "%s/Data/Shaders/Loose", rt_game_dir);
    DIR *d = opendir(dir);
    if (!d) {
        char p1[1500], p2[1500], p3[1500];
        if (!path_join_ci(p1, sizeof p1, rt_game_dir, "Data")) return 0;
        if (!path_join_ci(p2, sizeof p2, p1, "Shaders")) return 0;
        if (!path_join_ci(p3, sizeof p3, p2, "Loose")) return 0;
        d = opendir(p3);
        if (!d) return 0;
    }
    struct dirent *e;
    int found = 0;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l > 4 && (!strcasecmp(e->d_name + l - 4, ".pso") || !strcasecmp(e->d_name + l - 4, ".vso"))) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}
static void ini_load_stewie(void) {
    ini_load(stewie_path);
    if (stewie_overrides_loaded) return;
    stewie_overrides_loaded = 1;
    char dir[1500];
    snprintf(dir, sizeof dir, "%s/Data/NVSE/Plugins/Tweaks/INIs", rt_game_dir);
    DIR *d = opendir(dir);
    if (!d) {
        char p1[1500], p2[1500], p3[1500], p4[1500];
        if (!path_join_ci(p1, sizeof p1, rt_game_dir, "Data")) return;
        if (!path_join_ci(p2, sizeof p2, p1, "NVSE")) return;
        if (!path_join_ci(p3, sizeof p3, p2, "Plugins")) return;
        if (!path_join_ci(p4, sizeof p4, p3, "Tweaks")) return;
        if (!path_join_ci(dir, sizeof dir, p4, "INIs")) return;
        d = opendir(dir);
        if (!d) return;
    }
    char *names[256];
    int nn = 0;
    struct dirent *e;
    while ((e = readdir(d)) && nn < 256) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcasecmp(e->d_name + l - 4, ".ini")) names[nn++] = strdup(e->d_name);
    }
    closedir(d);
    for (int i = 1; i < nn; i++) {
        char *k = names[i];
        int j = i - 1;
        while (j >= 0 && strcasecmp(names[j], k) > 0) { names[j + 1] = names[j]; j--; }
        names[j + 1] = k;
    }
    for (int i = 0; i < nn; i++) {
        char full[1700];
        snprintf(full, sizeof full, "%s/%s", dir, names[i]);
        ini_load_file_into(stewie_path, full);
        free(names[i]);
    }
}
static double tweak_number(const char *file, const char *section, const char *key, double fallback) {
    IniVal *v = ini_find(file, section, key, 0);
    if (!v) return fallback;
    char *end;
    double x = strtod(v->val, &end);
    return end != v->val && isfinite(x) ? x : fallback;
}
static int tweak_bool(const char *file, const char *section, const char *key, int fallback) {
    IniVal *v = ini_find(file, section, key, 0);
    if (!v) return fallback;
    if (!strcasecmp(v->val, "true") || !strcasecmp(v->val, "yes") || !strcasecmp(v->val, "on")) return 1;
    if (!strcasecmp(v->val, "false") || !strcasecmp(v->val, "no") || !strcasecmp(v->val, "off")) return 0;
    return tweak_number(file, section, key, fallback) != 0;
}
int fme_vats_lag, fme_weapon_timer, fme_muzzle_light, fme_vats_cancel;
int fme_external_emittance, fme_dof_fix, fme_actor_cause, fme_viewmodel_shake;
int fme_fast_title, fme_no_name_limit, fme_cancel_opposites;
int fme_remove_downloads, fme_no_min_companion_dist, fme_strength_all_throwables;
int fme_reload_jams_agility, fme_npc_limb_fall_dmg;
static int fme_agi_move_speed, fme_agi_move_player, fme_agi_move_npcs;
static double fme_agi_move_mult;
static int fme_hidden_frags;
static int fme_no_xp_in_combat;
static uint32_t fme_combat_xp_delay_ms;
static int fme_no_disarm_companions;
static int fme_skip_skill_menu_opt;
// Phase 4 batch 2 Stewie options ([Tweaks], default off) and their sub-section values.
int fme_partial_reloads, fme_run_slower_water, fme_slow_breath, fme_lightstep_companions;
int fme_reload_no_ammo_swap, fme_vats_exit_key, fme_delay_levelup, fme_delay_reputation;
int fme_keep_stuck_proj, fme_pa_no_screen_blood, fme_armor_no_blood_decals;
int fme_vats_exit_instant, fme_breath_meter_out;
static double fme_breath_regain_rate = 0.20, fme_wading_mult = 0.4;
static int instant_continue, skip_load_confirmation, load_main_only, unlocked_zones;
static int wait_real_time;
static double wait_seconds;

int fme_instant_continue(void) {
    if (!instant_continue || !fx || !fx->call) return 0;
    fx->call(0x7d3190, 0, NULL);
    return 1;
}

static int skip_load_prompt(uint32_t menu) {
    if (!skip_load_confirmation || !ptr_ok(menu)) return 0;
    uint32_t flags = rds32(menu + 0x1a8);
    // Never auto-confirm deletion or overwriting a save.
    return !(flags & (0x2000 | 8)) && (!load_main_only || !(flags & 1));
}

int fme_load_selected(uint32_t menu) {
    if (!skip_load_prompt(menu) || !fx || !fx->call) return 0;
    fx->call(0x7d3470, 0, NULL);
    return 1;
}

int fme_skip_load_back(void) {
    return skip_load_prompt(rds32(0x11daac0));
}

// Vanilla compares against one second. Keep FCOMP and its x87 stack effect.
double fme_sleep_wait_elapsed(double elapsed) {
    if (wait_seconds <= 0) return elapsed;
    float scale = wait_real_time ? rdsf(0x11ac3a0) : 1;
    if (scale > 0 && isfinite(scale)) elapsed /= scale;
    return elapsed / wait_seconds;
}

int fme_scaled_zone_level(uint32_t zone) {
    if (!unlocked_zones || !fx || !fx->call_this) return -1;
    // BGSEncounterZone::CalcScaledLevel respects strict minimum levels and
    // fLevelScalingMult without consulting or modifying the saved level.
    if (!ptr_ok(zone) || !ptr_ok(player())) return 0;
    return fx->call_this(0x526190, zone, 0, NULL) & 0xffff;
}

int fme_fast_hacking, fme_fast_save, fme_fast_dialog, fme_fast_lockpick;
int fme_hide_harmless, fme_kill_source, fme_blast_direction, fme_real_hold;
float fme_light_interval;
_Atomic int fme_zlib_update;
int fme_alpha_blend, fme_tex_effect, fme_patch_particles;
static int jg_patches_loaded, jg_chem_duration;
static int jg_patch[9];
int fme_jg_load_interval, fme_jg_add_messages;
static int jg_death_voice, jg_no_pain;
static float jg_death_seconds, jg_previous_distance;
static void jg_patches_init(void);

static void fme_early_render_config_init(void) {
    if (early_render_loaded || !rt_game_dir[0]) return;
    pthread_mutex_lock(&render_config_mutex);
    if (early_render_loaded) {
        pthread_mutex_unlock(&render_config_mutex);
        return;
    }
    if (!fx) fx = fme_api();
    const char *file = "MacBethVNV.ini";
    fme_clear_ini(file);
    ini_load(file);
    int has_hrlm = data_file_exists("NVSE/Plugins/HighResLocalMaps.ini");
    int hrlm_default = 0;
    if (has_hrlm) {
        const char *hr = "../NVSE/Plugins/HighResLocalMaps.ini";
        fme_clear_ini(hr);
        ini_load(hr);
        double sc = tweak_number(hr, "Main", "iResScale", 1);
        hrlm_default = (sc == 0) ? 256 : (sc == 2) ? 1024 : 512;
    }
    double hrlm_ov = tweak_number(file, "Fixes", "HighResLocalMaps", -1);
    if (hrlm_ov == 0) fme_local_map_res = 0;
    else if (hrlm_ov == 256 || hrlm_ov == 512 || hrlm_ov == 1024) fme_local_map_res = (int)hrlm_ov;
    else fme_local_map_res = hrlm_default;
    int has_loose = has_loose_shaders_dir();
    fme_shader_loader = tweak_number(file, "Fixes", "ShaderLoader", has_loose ? 1 : 0) != 0;
    // LOD Flicker Fix ships 219 stripped-CTAB shaders whose depth convention is Reverse-Z. Follow
    // the staged pack for this profile (GRASS2000.vso is unique to that mod); [Fixes]
    // LODFlickerFix=0 or 1 remains an explicit per-profile override, and profiles without the
    // pack stay in the engine's original depth convention.
    int has_lod_pack = has_loose && data_file_exists("Shaders/Loose/GRASS2000.vso");
    fme_lod_flicker_fix = fme_shader_loader && has_loose &&
                          tweak_number(file, "Fixes", "LODFlickerFix", has_lod_pack ? 1 : 0) != 0;
    fme_allow_unsafe_shaders = tweak_number(file, "Fixes", "AllowUnsafeLooseShaders", 0) != 0;
    // Default enablement follows the staged loose shader pack (the loose loader sees the active VFS). The
    // explicit options let a profile opt out (or pin a pack on for a run).
    int has_depth_resolve = has_loose && data_file_exists("Shaders/Loose/ISDOF.pso");
    int has_vp_terrain = has_loose && data_file_exists("Shaders/Loose/SLS2002.vso");
    fme_depth_resolve = fme_shader_loader && has_depth_resolve &&
                        tweak_number(file, "Fixes", "DepthResolve", 1) != 0;
    fme_vp_terrain = fme_shader_loader && has_vp_terrain &&
                     tweak_number(file, "Fixes", "VanillaPlusTerrain", 1) != 0;
    // Vanilla Plus Particles needs its staged vertex/soft-pixel pack and the depth texture
    // provider. The pack is present only in Extended; Base keeps the particle provider off even
    // if a LOD Flicker Fix copy of the NOLIGHT vertex shaders is staged.
    int has_vp_particles = has_loose &&
                           data_file_exists("Shaders/Loose/NOLIGHTTEXSOFT.pso") &&
                           data_file_exists("Shaders/Loose/NOLIGHT000.vso");
    fme_vp_particles = fme_shader_loader && has_vp_particles && fme_depth_resolve &&
                       tweak_number(file, "Fixes", "VanillaPlusParticles", 1) != 0;
    early_render_loaded = 1;
    pthread_mutex_unlock(&render_config_mutex);
}
int fme_shader_loader_active(void) {
    fme_early_render_config_init();
    return fme_shader_loader;
}
int fme_local_map_size(void) {
    fme_early_render_config_init();
    return fme_local_map_res;
}
// Metal also queries this on the presentation thread. Only the guest hooks
// should initialize the VFS-backed configuration.
int fme_render_depth_reversed(void) {
    return early_render_loaded && fme_lod_flicker_fix;
}
int fme_lff_active(void) {
    fme_early_render_config_init();
    return fme_lod_flicker_fix;
}

static void fme_early_phase4_config_init(void) {
    if (early_phase4_loaded || !rt_game_dir[0]) return;
    pthread_mutex_lock(&phase4_config_mutex);
    if (early_phase4_loaded) {
        pthread_mutex_unlock(&phase4_config_mutex);
        return;
    }
    if (!fx) fx = fme_api();
    const char *hnvse = "../NVSE/Plugins/hNVSE.ini";
    if (data_file_exists("NVSE/Plugins/hNVSE.ini")) {
        ini_load(hnvse);
        fme_hnvse_merge_regions = tweak_number(hnvse, "Main", "bMergeRegionLists", 1) != 0;
    } else {
        fme_hnvse_merge_regions = 0;
    }
    ini_load_stewie();
    fme_skip_intro_video = tweak_number(stewie_path, "Tweaks", "bSkipIntroVideo", 0) != 0;
    early_phase4_loaded = 1;
    pthread_mutex_unlock(&phase4_config_mutex);
}

static int fme_stewie_compat;

void fme_load_native_fixes(void) {
    itr_startup();
    ini_load_stewie();
    fme_stewie_compat = data_file_exists("NVSE/Plugins/nvse_stewie_tweaks.ini");
    opt_patches_loaded = 0;
    opt_patches_init();
    jg_patches_loaded = 0;
    jg_patches_init();
#define OPTION(key) (tweak_number(stewie_path, "Tweaks", key, 0) != 0)
    instant_continue = OPTION("bInstantContinueButton");
    skip_load_confirmation = OPTION("bSkipLoadSaveConfirmationPrompt");
    load_main_only = tweak_number(stewie_path, "Skip Load Confirmation", "bMainMenuOnly", 0) != 0;
    unlocked_zones = OPTION("bNoLockEncounterZoneLevels");
    fme_cancel_opposites = OPTION("bLeftAndRightCancelEachOther");
    fme_no_name_limit = OPTION("bNoPlayerNameLimit");
    fme_fast_title = OPTION("bFasterTitleMenu");
    if (fme_fast_title && tweak_number(stewie_path, "Faster Main Menu", "bSkipLoadScreenWait", 1))
        fme_fast_title |= 2;
    wait_real_time = tweak_number(stewie_path, "Sleep Wait", "bDontScaleWithTimescale", 1) != 0;
    wait_seconds = OPTION("bFasterSleepWait") ? tweak_number(stewie_path, "Sleep Wait", "iWaitTimeMS", 300) * .001 : 0;
    fme_vats_cancel = OPTION("bLessRestrictiveVATSMenu");
    fme_fast_hacking = OPTION("bFasterHackingTransition");
    fme_fast_save = OPTION("bFasterSaveMenuClose");
    fme_fast_dialog = OPTION("bDecreasedDialogueClickDelay");
    fme_fast_lockpick = OPTION("bFasterEnterLockpickMenu");
    fme_hide_harmless = OPTION("bHideGrenadeIndicatorForNoDamageExplosions");
    fme_kill_source = OPTION("bFixKillChallengeSourceWeapon");
    fme_blast_direction = OPTION("bExplosionKnockbackDirectionFix");
    fme_real_hold = OPTION("bPipboyLightAndHolsteringIgnoreTimescale");
    fme_weightless_worn_armor = OPTION("bWeightlessWornArmor");
    fme_weightless_worn_pa = OPTION("bWeightlessWornPowerArmor");
    fme_npc_diff_fix = OPTION("bDifficultyDoesntAffectNPCToNPCDamage");
    fme_crouch_equip = OPTION("bCrouchWhileEquippingWeapons");
    fme_burst_casings = OPTION("bAmmoBurstCaseCountFix");
    fme_npc_casings = OPTION("bNPCsEarnAmmoCasings");
    fme_vats_shift_filter = OPTION("bShiftIgnoresFriendlyVATS");
    fme_vats_hide_friendly = tweak_number(stewie_path, "VATS", "bHideFriendliesByDefault", 0) != 0;
    fme_killcam_mask = (OPTION("bHideHealthbarInKillcams") ? 0x08u : 0) |
                       (OPTION("bHideCrosshairInKillcams") ? 0x40u : 0);
    fme_vats_stop_follow = OPTION("bVATSStopFollowingDeadTargets");
    fme_vats_stop_burst = OPTION("bVATSStopBurstIfTargetDead");
    fme_vats_dequeue_disarm = OPTION("bVATSDequeueWeaponShotsOnDisarm");
    fme_player_melee_no_scale = OPTION("bPlayerMeleeDamageIgnoresScale");
    fme_player_ranged_no_scale = OPTION("bPlayerNonMeleeDamageIgnoresScale");
    fme_skip_intro_video = OPTION("bSkipIntroVideo");
    double interval = tweak_number(stewie_path, "Detection Light Timer", "fIntervalTimer", .25);
    fme_light_interval = OPTION("bMoreFrequentNPCLightUpdates") && interval > 0 && interval <= 60 ? interval : 0;
    fme_remove_downloads = OPTION("bRemoveDownloadsButton");
    fme_no_min_companion_dist = OPTION("bNoMinCompanionMapDistance");
    fme_strength_all_throwables = OPTION("bStrengthAffectsAllThrowables");
    fme_reload_jams_agility = OPTION("bReloadJamsAffectedByAgility");
    fme_agi_move_speed = OPTION("bAgilityScalesMovementSpeed");
    fme_agi_move_player = tweak_number(stewie_path, "Agility Scales Movement Speed", "bPlayer", 1) != 0;
    fme_agi_move_npcs = tweak_number(stewie_path, "Agility Scales Movement Speed", "bNPCs", 1) != 0;
    fme_agi_move_mult = tweak_number(stewie_path, "Agility Scales Movement Speed", "fAgilityMovementSpeedMult", 0.02);
    fme_hidden_frags = OPTION("bHiddenFragsFix");
    fme_npc_limb_fall_dmg = OPTION("bNPCsTakeLimbFallDamage");
    fme_no_xp_in_combat = OPTION("bNoXPBarInCombat");
    double combat_xp_delay = tweak_number(stewie_path, "Combat XP", "iCombatXPDelayMS", 3000);
    fme_combat_xp_delay_ms = combat_xp_delay > 0 ? (uint32_t)combat_xp_delay : 0;
    fme_no_disarm_companions = OPTION("bNoDisarmCompanions");
    fme_skip_skill_menu_opt = OPTION("bSkipSkillMenuIfNoPointsToAssign");
    fme_partial_reloads = OPTION("bPartialReloads");
    fme_run_slower_water = OPTION("bRunSlowerInWater");
    fme_slow_breath = OPTION("bSlowBreathRegen");
    fme_lightstep_companions = OPTION("bLightStepAffectsCompanions");
    fme_reload_no_ammo_swap = OPTION("bReloadingWithNoAmmoSwapsAmmoTypes");
    fme_vats_exit_key = OPTION("bVatsExitKey");
    fme_delay_levelup = OPTION("bDelayPostCombatLevelUp");
    fme_delay_reputation = OPTION("bDelayPostCombatReputationPopup");
    fme_keep_stuck_proj = OPTION("bNoDespawnVisibleStuckProjectiles");
    fme_pa_no_screen_blood = OPTION("bPowerArmorPreventsScreenBlood");
    fme_armor_no_blood_decals = OPTION("bArmorPreventsBloodDecals");
    fme_vats_exit_instant = tweak_number(stewie_path, "VATS Exit Key", "bInstantEnd", 1) != 0;
    double wading = tweak_number(stewie_path, "Water Scales Movement Speed", "bWadingMovementMult", 0.4);
    fme_wading_mult = tweak_number(stewie_path, "Water Scales Movement Speed", "fWadingMovementMult", wading);
    fme_breath_regain_rate = tweak_number(stewie_path, "Water Breath", "fBreathRegainRate", 0.20);
    fme_breath_meter_out = tweak_number(stewie_path, "Water Breath", "bShowBreathMeterOutOfWater", 1) != 0;
#undef OPTION
    // Existing Wabbajack profiles omit native-only archives. Recognize the
    // Base plugin combination, with per-feature overrides in Data/Config.
    uint32_t dh = rds32(0x11c3f2c);
    int base = dh && rds32(dh + 0x218) && plugin_loaded("ML Utilities Checker.esm") &&
               plugin_loaded("d20Fixes.esm") && plugin_loaded("d20Consistency.esm");
    const char *file = "MacBethVNV.ini";
    ini_load(file);
    fme_weapon_timer = tweak_number(file, "Fixes", "FastWeaponLagFix", base) != 0;
    fme_vats_lag = tweak_number(file, "Fixes", "VATSLagFix", base) != 0;
    fme_muzzle_light = tweak_number(file, "Fixes", "MuzzleFlashLightFix", base) != 0;
    fme_external_emittance = tweak_number(file, "Fixes", "ExternalEmittanceFix", base) != 0;
    fme_dof_fix = tweak_number(file, "Fixes", "DepthOfFieldFix", base) != 0;
    fme_actor_cause = tweak_number(file, "Fixes", "ActorCauseSaveBloatFix", base) != 0;
    fme_viewmodel_shake = tweak_number(file, "Fixes", "ViewmodelShakeFix", base) != 0;
    fme_zlib_update = tweak_number(file, "Fixes", "zlibUpdate", base) != 0;
    int has_fart = data_file_exists("NVSE/Plugins/FART.ini");
    int alpha = tweak_number(file, "Fixes", "AlphaFixes", (base || has_fart) ? 1 : 0) != 0;
    const char *fart = "../NVSE/Plugins/FART.ini";
    if (alpha) ini_load(fart);
    fme_alpha_blend = alpha && tweak_number(fart, "Main", "bAlphaBlendFix", 1) != 0;
    fme_tex_effect = alpha && tweak_number(fart, "Main", "bTexEffectFix", 1) != 0;
    fme_patch_particles = alpha && tweak_number(fart, "Main", "bForcePatchParticles", 1) != 0;

    // Keep the same render policy used to create the cached shaders before frame 300.
    fme_early_render_config_init();

    // Recovered native plugin configurations (only when their INI files are present).
    const char *lodfix = "../NVSE/Plugins/LOD Fixes.ini";
    if (data_file_exists("NVSE/Plugins/LOD Fixes.ini")) {
        ini_load(lodfix);
        fme_lod_use_specular = tweak_number(lodfix, "Main", "bUseSpecular", 0) != 0;
    } else {
        fme_lod_use_specular = 0;
    }
    if (data_file_exists("config/ThirdPersonAimFix.ini")) {
        ini_load("ThirdPersonAimFix.ini");
        double bl = tweak_number("ThirdPersonAimFix.ini", "Main", "iBlend", 100);
        if (bl < 0) bl = 0;
        if (bl > 100) bl = 100;
        fme_third_person_aim_blend = (int)bl;
    } else {
        fme_third_person_aim_blend = -1;
    }
    const char *hnvse = "../NVSE/Plugins/hNVSE.ini";
    if (data_file_exists("NVSE/Plugins/hNVSE.ini")) {
        ini_load(hnvse);
        fme_hnvse_merge_regions = tweak_number(hnvse, "Main", "bMergeRegionLists", 1) != 0;
    } else {
        fme_hnvse_merge_regions = 0;
    }
    early_phase4_loaded = 1;
    const char *moonlight = "../NVSE/Plugins/MoonlightNVSE.ini";
    if (data_file_exists("NVSE/Plugins/MoonlightNVSE.ini")) {
        ini_load(moonlight);
        fme_moonlight_phase = tweak_number(moonlight, "Main", "bMoonPhaseBrightness", 1) != 0;
    } else {
        fme_moonlight_phase = 0;
    }
    // Expose companion settings to GetINI* using the same paths as the scripts.
    // These snapshots do not advertise DLLs or activate their unported features.
    static const char *const companions[] = {
        "../NVSE/Plugins/ShowOffNVSE.ini", "../NVSE/Plugins/CloudUpgrade.ini",
        "../NVSE/Plugins/BetterCaravan.ini", "../NVSE/Plugins/DiaMoveNVSE.ini",
        "../NVSE/Plugins/improved_console.ini", "../NVSE/Plugins/NVTF.ini",
    };
    for (size_t i = 0; i < sizeof companions / sizeof companions[0]; ++i)
        if (data_file_exists(companions[i] + 3)) ini_load(companions[i]);

    // Phase 6C native handlers. The companion INIs supply the same defaults their Windows plugins use.
    fme_viewmodel_shading_fix = tweak_number(file, "Fixes", "ViewmodelShadingFix", base) != 0;
    fme_high_res_water_fog = tweak_number(file, "Fixes", "HighResWaterFog", base) != 0;
    fme_high_res_screens = tweak_number(file, "Fixes", "HighResolutionScreens", base) != 0;
    fme_climate_control = tweak_number(file, "Fixes", "ClimateControl", base) != 0;
    int has_moonlight = data_file_exists("NVSE/Plugins/MoonlightNVSE.ini");
    fme_moonlight_nvse = tweak_number(file, "Fixes", "MoonlightNVSE", has_moonlight) != 0;
    static const float moon_defaults[5] = {0.0f, 0.33f, 0.5f, 0.9f, 1.0f};
    for (int i = 0; i < 5; i++) fme_moon_mult[i] = moon_defaults[i];
    if (has_moonlight) {
        ini_load(moonlight);
        for (int i = 0; i < 5; i++) {
            char key[24];
            snprintf(key, sizeof key, "fMoonMult%d", i);
            fme_moon_mult[i] = (float)tweak_number(moonlight, "Main", key, moon_defaults[i]);
        }
    }
    int has_cloud = data_file_exists("NVSE/Plugins/CloudUpgrade.ini");
    fme_cloud_upgrade = tweak_number(file, "Fixes", "CloudUpgrade", has_cloud) != 0;
    fme_cloud_speed = 100.0f;
    fme_cloud_max_speed = 5.0f;
    fme_cloud_volatility = 5.0f;
    static const float cloud_ss[4] = {0.2f, 1.0f, 0.7f, 0.3f};
    static const float cloud_sv[4] = {0.2f, 0.3f, 0.4f, 0.5f};
    for (int i = 0; i < 4; i++) {
        fme_cloud_sub_speed[i] = cloud_ss[i];
        fme_cloud_sub_volatility[i] = cloud_sv[i];
    }
    if (has_cloud) {
        const char *cloud = "../NVSE/Plugins/CloudUpgrade.ini";
        ini_load(cloud);
        fme_cloud_speed = (float)tweak_number(cloud, "Global", "Speed", 100.0);
        fme_cloud_max_speed = (float)tweak_number(cloud, "Global", "MaxSpeed", 5.0);
        fme_cloud_volatility = (float)tweak_number(cloud, "Global", "Volatility", 5.0);
        for (int i = 0; i < 4; i++) {
            char sec[16];
            snprintf(sec, sizeof sec, "Layer %d", i + 1);
            fme_cloud_sub_speed[i] = (float)tweak_number(cloud, sec, "SubSpeed", cloud_ss[i]);
            fme_cloud_sub_volatility[i] = (float)tweak_number(cloud, sec, "SubVolatility", cloud_sv[i]);
        }
    }
    int has_diamove = data_file_exists("NVSE/Plugins/DiaMoveNVSE.ini");
    fme_diamove = tweak_number(file, "Fixes", "DiaMoveNVSE", has_diamove) != 0;
    fme_extra_cameras = tweak_number(file, "Fixes", "ExtraCameras", 1) != 0;
    if (getenv("FME_NO_EXTRA_CAMERAS")) fme_extra_cameras = 0;
    fme_dia_turn_frames = 25;
    fme_dia_disable_spine_turn = 1;
    if (has_diamove) {
        const char *dia = "../NVSE/Plugins/DiaMoveNVSE.ini";
        ini_load(dia);
        fme_dia_turn_frames = (int)tweak_number(dia, "ControlNode", "framesNeededToTurn45Degree", 25);
        fme_dia_disable_spine_turn =
            tweak_bool(dia, "Spine2ControlNode", "bDisable3rdUnarmedMeleeSpineTurn", 1);
    }

    if (fx && fx->log) {
        if (base || alpha || fme_zlib_update)
            fx->log("native fixes: zlib %d, alpha blend %d, texture effects %d, particles %d",
                    (int)fme_zlib_update, fme_alpha_blend, fme_tex_effect, fme_patch_particles);
        if (base || fme_weapon_timer || fme_vats_lag || fme_muzzle_light || fme_external_emittance ||
            fme_dof_fix || fme_actor_cause || fme_viewmodel_shake)
            fx->log("native fixes: weapon timer %d, VATS lag %d, muzzle light %d, NPC light %.3f s, real-time holds %d, VATS cancel %d, external emittance %d, DoF %d, ActorCause %d, viewmodel %d",
                    fme_weapon_timer, fme_vats_lag, fme_muzzle_light, fme_light_interval, fme_real_hold,
                    fme_vats_cancel, fme_external_emittance, fme_dof_fix, fme_actor_cause, fme_viewmodel_shake);
        if (fme_shader_loader) {
            pthread_mutex_lock(&shader_mutex);
            int loaded = n_loose_loaded, skipped = n_loose_skipped;
            pthread_mutex_unlock(&shader_mutex);
            fx->log("shader loader: %d overrides, %d incompatible files at startup (FME_SHADER_TRACE=1 for details)",
                    loaded, skipped);
        }
        if (fme_shader_loader || fme_lod_flicker_fix || fme_allow_unsafe_shaders || fme_local_map_res ||
            fme_third_person_aim_blend >= 0 || fme_hnvse_merge_regions || fme_moonlight_phase ||
            fme_lod_use_specular)
            fx->log("native phase3: shader loader %d, LODFlickerFix %d, unsafe shaders %d, local map res %d, 3rd-person aim %d, LOD specular %d, hNVSE regions %d, moonlight phase %d",
                    fme_shader_loader, fme_lod_flicker_fix, fme_allow_unsafe_shaders, fme_local_map_res,
                    fme_third_person_aim_blend, fme_lod_use_specular, fme_hnvse_merge_regions,
                    fme_moonlight_phase);
        if (fme_depth_resolve || fme_vp_terrain || fme_vp_particles)
            fx->log("native phase5: DepthResolve=%d, VanillaPlusTerrain=%d, VanillaPlusParticles=%d",
                    fme_depth_resolve, fme_vp_terrain, fme_vp_particles);
        fx->log("native phase6c: ViewmodelShading=%d, WaterFog=%d, HighResScreens=%d, Moonlight=%d, ClimateControl=%d, CloudUpgrade=%d, DiaMove=%d, ExtraCameras=%d",
                fme_viewmodel_shading_fix, fme_high_res_water_fog, fme_high_res_screens, fme_moonlight_nvse,
                fme_climate_control, fme_cloud_upgrade, fme_diamove, fme_extra_cameras);
        if (fme_hnvse_merge_regions || fme_third_person_aim_blend > 0 || fme_jip_ignore_dtdr ||
            fme_jg_no_muzzle_cooldown || fme_weightless_worn_armor || fme_weightless_worn_pa ||
            fme_npc_diff_fix || fme_skip_intro_video || fme_itr_kill_actor_xp_fix ||
            fme_itr_los_crash_fix || fme_itr_slowmo_physics_fix)
            fx->log("native phase4: hNVSE=%d (%d merges), 3pAim=%d, ignoreDTDR=%d, noMuzzleCD=%d, weightlessArmor=%d/%d, npcDiff=%d, skipIntro=%d, itrKillXP=%d, itrLOS=%d, itrSlowMo=%d",
                    fme_hnvse_merge_regions, n_hnvse_merges, fme_third_person_aim_blend, fme_jip_ignore_dtdr,
                    fme_jg_no_muzzle_cooldown, fme_weightless_worn_armor, fme_weightless_worn_pa,
                    fme_npc_diff_fix, fme_skip_intro_video, fme_itr_kill_actor_xp_fix,
                    fme_itr_los_crash_fix, fme_itr_slowmo_physics_fix);
        if (fme_itr_save_size || fme_jg_add_messages || fme_opt_patch("bGameDaysPassedFix"))
            fx->log("native VNV fixes: saveSize=%d, doorPinch=%d, doorOwner=%d, karma=%d, music=%d, guards=%d/%d/%d/%d, JIP=%d/%d/%d/%d/%d/%d, JG=%d/%d/%d/%d/%d/%d/%d/%d",
                    fme_itr_save_size, fme_itr_door_pinch, fme_itr_door_ownership, fme_itr_lockpick_karma,
                    fme_itr_music_reset, fme_itr_detection_guard, fme_itr_pathing_guard, fme_itr_navmesh_guard,
                    fme_itr_havok_guard, fme_opt_patch("bGameDaysPassedFix"), fme_opt_patch("bHardcoreNeedsFix"),
                    fme_opt_patch("bNoFailedScriptLocks"), fme_opt_patch("bQttSelect"),
                    fme_opt_patch("bVoiceModulationFix"), fme_opt_patch("bSneakBoundingBoxFix"),
                    jg_patch[3], jg_patch[4], jg_patch[5], jg_patch[7], jg_no_pain, jg_death_voice,
                    fme_jg_add_messages, fme_jg_load_interval);
        if (fme_itr_vats_projectile_fix || fme_itr_armor_dtdr_fix ||
            fme_itr_combat_item_timer_fix || fme_jip_proj_impact_dmg)
            fx->log("native combat fixes: vatsProjectile=%d, armorDTDR=%d, combatTimer=%d, projImpactDmg=%d",
                    fme_itr_vats_projectile_fix, fme_itr_armor_dtdr_fix,
                    fme_itr_combat_item_timer_fix, fme_jip_proj_impact_dmg);
        if (fme_vats_shift_filter || fme_killcam_mask || fme_crouch_equip ||
            fme_burst_casings || fme_npc_casings || fme_vats_stop_follow ||
            fme_vats_stop_burst || fme_vats_dequeue_disarm || fme_player_melee_no_scale || fme_player_ranged_no_scale)
            fx->log("native combat: crouchEquip=%d, burstCasings=%d, npcCasings=%d, vatsStopFollow=%d, vatsStopBurst=%d, vatsDisarm=%d, playerNoScale=%d/%d, vatsShift=%d/%d, killcamMask=0x%x",
                    fme_crouch_equip, fme_burst_casings, fme_npc_casings, fme_vats_stop_follow,
                    fme_vats_stop_burst, fme_vats_dequeue_disarm, fme_player_melee_no_scale, fme_player_ranged_no_scale,
                    fme_vats_shift_filter, fme_vats_hide_friendly, fme_killcam_mask);
        if (fme_remove_downloads || fme_no_min_companion_dist || fme_strength_all_throwables ||
            fme_reload_jams_agility || fme_agi_move_speed || fme_hidden_frags ||
            fme_npc_limb_fall_dmg || fme_no_xp_in_combat || fme_no_disarm_companions ||
            fme_skip_skill_menu_opt || fme_partial_reloads || fme_run_slower_water || fme_slow_breath ||
            fme_lightstep_companions || fme_reload_no_ammo_swap || fme_vats_exit_key ||
            fme_delay_levelup || fme_delay_reputation || fme_keep_stuck_proj ||
            fme_pa_no_screen_blood || fme_armor_no_blood_decals)
            fx->log("native stewie: removeDownloads=%d, noMinCompanionDist=%d, strengthAllThrowables=%d, reloadJamsAgility=%d, agilityMoveSpeed=%d (%d/%d, %.3f), hiddenFrags=%d, npcLimbFallDamage=%d, noXPBarInCombat=%d (delay=%u), noDisarmCompanions=%d, skipSkillMenu=%d, partialReloads=%d, slowerInWater=%d (mult=%.4f), slowBreath=%d (rate=%.3f, meter=%d), lightStepCompanions=%d, reloadSwapAmmo=%d, vatsExitKey=%d (instant=%d), delayLevelUp=%d, delayReputation=%d, keepStuckProjectiles=%d, powerArmorScreenBlood=%d, armorBloodDecals=%d",
                    fme_remove_downloads, fme_no_min_companion_dist, fme_strength_all_throwables,
                    fme_reload_jams_agility, fme_agi_move_speed, fme_agi_move_player, fme_agi_move_npcs,
                    fme_agi_move_mult, fme_hidden_frags, fme_npc_limb_fall_dmg, fme_no_xp_in_combat,
                    fme_combat_xp_delay_ms, fme_no_disarm_companions, fme_skip_skill_menu_opt,
                    fme_partial_reloads, fme_run_slower_water, fme_wading_mult, fme_slow_breath,
                    fme_breath_regain_rate, fme_breath_meter_out, fme_lightstep_companions,
                    fme_reload_no_ammo_swap, fme_vats_exit_key, fme_vats_exit_instant,
                    fme_delay_levelup, fme_delay_reputation, fme_keep_stuck_proj,
                    fme_pa_no_screen_blood, fme_armor_no_blood_decals);
        if (fme_partial_reloads)
            fx->log("native stewie blocked: bPartialReloads needs AnimSequenceMultipleEx vtable/method "
                    "overrides (0x4906F2 allocation path, 0x48F450 GetSequenceByIndex, PartialReloads class "
                    "layout) that cannot be expressed as declarative hooks.txt sites; not implemented");
    }
}

// ---- Phase 4 hook handlers -----------------------------------------------------------------------
// Stewie's AP regen entry point patch passes the global fists weapon when nothing is equipped.
uint32_t fme_ap_regen_weapon(uint32_t weapon) {
    if (weapon || !fme_stewie_compat) return weapon;
    uint32_t fists = rds32(0x011ca278u);
    return ptr_ok(fists) && FORM_TYPE(fists) == 40 ? fists : 0;
}
int fme_early_skip_intro(void) {
    fme_early_phase4_config_init();
    return fme_skip_intro_video;
}
void fme_hnvse_merge_xclr(uint32_t extra_list, uint32_t new_list) {
    fme_early_phase4_config_init();
    if (!fme_hnvse_merge_regions || !ptr_ok(extra_list) || !ptr_ok(new_list) || !fx) return;
    uint32_t ex = fx->call_this(0x410220, extra_list, 1, (uint32_t[]){4});
    if (!ptr_ok(ex)) return;
    uint32_t old_list = rds32(ex + 0x0c);
    if (!ptr_ok(old_list) || old_list == new_list) return;
    uint32_t node = old_list + 4;
    for (unsigned i = 0; i < 256 && ptr_ok(node); i++) {
        uint32_t region = rds32(node);
        if (ptr_ok(region)) fx->call_this(0x4f6600, new_list, 1, &region);
        node = rds32(node + 4);
    }
    n_hnvse_merges++;
    if ((n_hnvse_merges == 1 || n_hnvse_merges == 25 || n_hnvse_merges == 100) && fx->log)
        fx->log("hNVSE: merged %d XCLR cell region list(s)", n_hnvse_merges);
}
void fme_third_person_aim_fix(uint32_t shooter, uint32_t yaw_addr, uint32_t pitch_addr) {
    if (fme_third_person_aim_blend <= 0 || !ptr_ok(yaw_addr) || !ptr_ok(pitch_addr) || !fx) return;
    uint32_t pc = rds32(0x11dea3c);
    if (!ptr_ok(pc) || shooter != pc) return;
    if (rds8(pc + 0x64b) == 0) return;
    if (fx->call_this(0x44ddc0, 0x11f2250, 0, NULL) == 4) return;
    float t = (float)fme_third_person_aim_blend / 100.0f;
    if (t > 1.0f) t = 1.0f;
    float muzzle_yaw = rdsf(yaw_addr), muzzle_pitch = rdsf(pitch_addr);
    float pc_yaw = rdsf(pc + 0x2c) + rdsf(pc + 0x6e4);
    float pc_pitch = rdsf(pc + 0x24);
    float dy = atan2f(sinf(pc_yaw - muzzle_yaw), cosf(pc_yaw - muzzle_yaw));
    wrsf(yaw_addr, muzzle_yaw + dy * t);
    wrsf(pitch_addr, muzzle_pitch + (pc_pitch - muzzle_pitch) * t);
}
int fme_hit_ignores_dtdr(uint32_t hit_data) {
    if (!fme_jip_ignore_dtdr || !ptr_ok(hit_data)) return 0;
    uint32_t weap = rds32(hit_data + 0x30);
    return ptr_ok(weap) && (rds8(weap + 0x100) & 0x08) != 0;
}
int fme_worn_armor_weightless(uint32_t armor) {
    if (!ptr_ok(armor)) return 0;
    if (fme_weightless_worn_armor) return 1;
    return fme_weightless_worn_pa && (rds8(armor + 0x78) & 0x20) != 0;
}
int fme_skip_npc_difficulty(uint32_t is_target_pc, uint32_t attacker) {
    if (!fme_npc_diff_fix || is_target_pc || !ptr_ok(attacker) || !fx) return 0;
    uint32_t pc = rds32(0x11dea3c);
    if (attacker == pc) return 0;
    uint32_t vt = rds32(attacker);
    uint32_t fn = ptr_ok(vt) ? rds32(vt + 0x360) : 0;
    if (fn && (fx->call_this(fn, attacker, 0, NULL) & 0xff)) return 0;
    return 1;
}
int fme_ignore_player_damage_scale(uint32_t attacker, int melee) {
    if (!(melee ? fme_player_melee_no_scale : fme_player_ranged_no_scale)) return 0;
    return ptr_ok(attacker) && attacker == player();
}

double fme_agility_move_speed(uint32_t av_owner, double mult) {
    if (!fme_agi_move_speed || !ptr_ok(av_owner) || !fx || !fx->call_this) return mult;
    uint32_t pc = rds32(0x11dea3c);
    int is_player = ptr_ok(pc) && av_owner == pc + 0xa4u;
    if (!(is_player ? fme_agi_move_player : fme_agi_move_npcs)) return mult;
    uint32_t av = 5;
    fx->call_this(0x66ef50, av_owner, 1, &av);
    double agi = fpop(&(FMECall){.cpu = rt_cpu()});
    return mult * (1.0 + (agi - 5.0) * fme_agi_move_mult);
}

int fme_hidden_frags_valid(uint32_t weap) {
    if (!fme_hidden_frags || !ptr_ok(weap)) return 0;
    if (rds32(weap + 8) & 0x400u) return 0;
    uint32_t proj = rds32(weap + 0x118);
    return ptr_ok(proj) && (rds16(proj + 0x60) & 2u) != 0;
}

void fme_npc_fall_sound_flags(uint32_t actor, uint32_t esp) {
    if (!fme_npc_limb_fall_dmg || !ptr_ok(actor) || actor == rds32(0x11dea3c) || !ptr_ok(esp + 8)) return;
    uint32_t flags = rds32(esp + 8);
    flags = (flags & ~1u) | 2u;
    wrs32(esp + 8, flags);
}

int fme_hide_xp_in_combat(void) {
    if (!fme_no_xp_in_combat) return 0;
    uint32_t pc = rds32(0x11dea3c);
    uint32_t ms = rds32(0x11f63a8);
    if (ptr_ok(pc) && rds8(pc + 0xdf0) && !rds8(pc + 0xdf1)) {
        fme_last_combat_xp_ms = ms;
        return 1;
    }
    return fme_last_combat_xp_ms && (uint32_t)(ms - fme_last_combat_xp_ms) < fme_combat_xp_delay_ms;
}

int fme_no_disarm_companion(uint32_t actor) {
    return fme_no_disarm_companions && ptr_ok(actor) && rds8(actor + 0x18d) != 0;
}

int fme_companion_weapon_broke(uint32_t actor) {
    if (!fme_no_disarm_companion(actor) || !fx) return 0;
    uint32_t cc = 0;
    uint32_t vt = rds32(actor);
    uint32_t cc_fn = ptr_ok(vt) ? rds32(vt + 0x428) : 0;
    if (cc_fn && fx->call_this) cc = fx->call_this(cc_fn, actor, 0, NULL);
    if (!cc) {
        uint32_t proc = rds32(actor + 0x68);
        uint32_t pvt = ptr_ok(proc) ? rds32(proc) : 0;
        uint32_t getpkg = ptr_ok(pvt) ? rds32(pvt + 0x22c) : 0;
        uint32_t pkg = 0;
        if (rds8(actor + 0x104) && ptr_ok(proc) && getpkg && fx->call_this)
            pkg = fx->call_this(getpkg, proc, 0, NULL);
        if (ptr_ok(pkg) && rds32(pkg + 0x20) == 0x12) cc = pkg;
    }
    if (cc && fx->call_this) fx->call_this(0x97f6d0, cc, 1, (uint32_t[]){0});
    if (fx->call) fx->call(0x8d5cb0, 2, (uint32_t[]){actor, 8});
    uint32_t weapon = 0;
    uint32_t proc = rds32(actor + 0x68);
    uint32_t pvt = ptr_ok(proc) ? rds32(proc) : 0;
    uint32_t getwi = ptr_ok(pvt) ? rds32(pvt + 0x148) : 0;
    if (getwi && fx->call_this) {
        uint32_t wi = fx->call_this(getwi, proc, 0, NULL);
        if (ptr_ok(wi)) weapon = rds32(wi + 8);
    }
    if (!weapon && fx->call_this) weapon = fme_equipped_object(actor, 5);
    if (weapon && fx->call_this)
        fx->call_this(0x88c790, actor, 6, (uint32_t[]){weapon, 1, 0, 1, 0, 1});
    return 1;
}

void fme_skip_skill_menu(uint32_t menu) {
    if (!fme_skip_skill_menu_opt || !ptr_ok(menu) || !fx || !fx->call_this) return;
    if (rds32(menu + 0x5c) != 0 || !rds32(menu + 0xc4)) return;
    uint32_t vt = rds32(menu);
    uint32_t fn = ptr_ok(vt) ? rds32(vt + 0x0c) : 0;
    if (fn) fx->call_this(fn, menu, 2, (uint32_t[]){7, 0});
}

// ---- Phase 4 batch 2 Stewie Tweaks -------------------------------------------------------------

// One float through BGSEntryPoint::HandleEntryPoint. The 16-byte table at 0x1196ee0 says how many
// filters the entry point receives (the actor counts as one). Pass exactly those and the value.
static float fme_entrypoint_float(int ep, uint32_t actor, uint32_t filter1, uint32_t filter2, float value) {
    if (!fx || !fx->call || !ptr_ok(actor) || ep < 0 || ep >= 74) return value;
    int nf = (int)rds8(FNV_ENTRYPOINT_TABLE + 16u * (uint32_t)ep + 4) - 1;
    if (nf < 0 || nf > 2) return value;
    uint32_t val = gcalloc(1, 4);
    if (!val) return value;
    wrsf(val, value);
    uint32_t ga[6] = {(uint32_t)ep, actor, 0, 0, 0, 0};
    int n = 2;
    if (nf > 0) ga[n++] = filter1;
    if (nf > 1) ga[n++] = filter2;
    ga[n++] = val;
    fx->call(FNV_HANDLE_ENTRYPOINT, n, ga);
    float out = rdsf(val);
    gfree(val);
    return out;
}

// bRunSlowerInWater: the 0x8899EC block. Keep actor->inWater in sync with the percentage and
// clear the cached walk/run speeds whenever the actor was or is in water.
void fme_water_state(uint32_t actor, uint32_t in_water) {
    if (!ptr_ok(actor)) return;
    uint32_t was = rds8(actor + 0x14c);
    uint32_t now = in_water != 0;
    wrs8(actor + 0x14c, (uint8_t)now);
    if (was | now) {
        uint32_t process = rds32(actor + 0x68);
        uint32_t data = ptr_ok(process) ? rds32(process + 0x2c) : 0;
        if (ptr_ok(data)) wrs32(data + 0x44, rds32(data + 0x44) & 0xffffcfffu);
    }
}

// The 0x647EE0 tail of CalculateMovementSpeed: the reference loads moveSpeed (0 if not positive),
// then, when the actor wades in water and is not swimming/TCL, scales it by
// (1 - depth / 0.7 * fWadingMovementMult). The deep-water test returns its float on the x87 stack.
double fme_water_move_speed(uint32_t av_owner, double move_speed) {
    if (!fme_run_slower_water || !fx || !fx->call_this) return move_speed;
    if (!(move_speed > 0.0)) return 0.0;
    if (av_owner < 0xa4u) return move_speed;
    uint32_t actor = av_owner - 0xa4u;
    if (!ptr_ok(actor) || !rds8(actor + 0x14c) || rds8(0x11c3c0du)) return move_speed;
    uint32_t mover = rds32(actor + 0x190);
    if (!ptr_ok(mover)) return move_speed;
    uint32_t vt = rds32(mover);
    uint32_t getflags = ptr_ok(vt) ? rds32(vt + 0x20) : 0;
    if (getflags && (fx->call_this(getflags, mover, 0, NULL) & 0x800u)) return move_speed;
    float z = rdsf(actor + 0x38);
    uint32_t args[2] = {fbits(z), rds32(actor + 0x40)};
    fx->call_this(0x885560u, actor, 2, args);
    double deep = fpop(&(FMECall){.cpu = rt_cpu()});
    return move_speed * (1.0 - deep / 0.7 * fme_wading_mult);
}

// bSlowBreathRegen: replace the virtual SetDiveBreath call at 0x889A88. Non-players keep the
// vanilla reset; the player recovers fBreathRegainRate of max breath per second.
void fme_slow_breath_apply(uint32_t process, uint32_t actor, float max_breath) {
    if (!fme_slow_breath || !ptr_ok(process) || !fx || !fx->call_this) return;
    uint32_t vt = rds32(process);
    uint32_t setfn = ptr_ok(vt) ? rds32(vt + 0x2fc) : 0;
    if (!setfn) return;
    uint32_t bits = fbits(max_breath);
    if (actor != player()) {
        fx->call_this(setfn, process, 1, &bits);
        return;
    }
    uint32_t getfn = ptr_ok(vt) ? rds32(vt + 0x300) : 0;
    if (!getfn) return;
    fx->call_this(getfn, process, 0, NULL);
    float cur = (float)fpop(&(FMECall){.cpu = rt_cpu()});
    if (cur != max_breath) {
        float seconds = rdsf(0x11f6394u + 0x0c);
        float per_second = max_breath * (float)fme_breath_regain_rate;
        cur += seconds * per_second;
        if (cur > max_breath) cur = max_breath;
        bits = fbits(cur);
        fx->call_this(setfn, process, 1, &bits);
    } else {
        fme_breath_underwater = 0;
    }
}

// The 0x77E5F1 breath meter decision: show under water (remembering that the player went under),
// and also above water while the breath is still below 100% after such a dive.
int fme_breath_show(uint32_t bp) {
    if (rds8(bp - 0x11)) {
        fme_breath_underwater = 1;
        return 1;
    }
    if (!fme_breath_underwater) return 0;
    return rdd(bp - 0x3c) != 1.0;
}

// bLightStepAffectsCompanions: after the engine says the mine reacts, a teammate rolls the
// player's CalculateMineExplodeChance entry point. A failed roll sets the ignore-player flag.
int fme_lightstep_mine(uint32_t proj, uint32_t target, uint32_t source, uint32_t faction) {
    if (!fme_lightstep_companions || !ptr_ok(proj) || !ptr_ok(target) || !fx || !fx->call_this) return 0;
    if (!(fx->call_this(0x9c3930u, proj, 3, (uint32_t[]){target, source, faction}) & 0xff)) return 0;
    if (!rds8(target + 0x18d)) return 1;
    if (rds32(proj + 0xc8) & 0x4000u) return 0;
    float chance = fme_entrypoint_float(4, player(), rds32(proj + 0x20), 0, 100.0f);
    uint32_t limit = 100;
    uint32_t rng = fx->call ? fx->call(0x476c00u, 0, NULL) : 0;
    uint32_t roll = rng && fx->call_this ? fx->call_this(0xaa5230u, rng, 1, &limit) : 0;
    if ((float)roll >= chance) {
        wrs32(proj + 0xc8, rds32(proj + 0xc8) | 0x4000u);
        return 0;
    }
    return 1;
}

// bReloadingWithNoAmmoSwapsAmmoTypes: the HasAmmoForWeapon -> SwapAmmo branch of
// DoSwapAmmoOrWeapon. (bStewiesControls, the last-weapon fallback, is off in both profiles.)
static int fme_weapon_has_ammo(uint32_t actor, uint32_t weap) {
    uint32_t ammo = rds32(weap + 0xa8);   // TESObjectWEAP::ammo (0xA4) + BGSAmmoForm::ammo (+4)
    if (!ammo) return 1;
    uint32_t type = 0x15;
    uint32_t extra = fx->call_this(0x410220u, actor + 0x44, 1, &type);
    uint32_t ic = extra ? rds32(extra + 0x0c) : 0;
    if (!ic) return 0;
    if (FORM_TYPE(ammo) == 85) {   // BGSListForm: the list's head is embedded at +0x18
        for (uint32_t n = ammo + 0x18; n; n = rds32(n + 4)) {
            uint32_t item = rds32(n);
            if (item && (int32_t)fx->call_this(0x4c8f30u, ic, 1, &item) > 0) return 1;
        }
    }
    return (int32_t)fx->call_this(0x4c8f30u, ic, 1, &ammo) > 0;
}

static int fme_weapon_is_rockit(uint32_t weap) {
    uint32_t ammo = rds32(weap + 0xa8);
    if (!ammo || FORM_TYPE(ammo) != 85) return 0;
    uint32_t first = rds32(ammo + 0x18);
    return first && FORM_TYPE(first) != 41;
}

void fme_reload_swap_ammo_weapon(uint32_t pc, uint32_t weap) {
    if (!fme_reload_no_ammo_swap || !ptr_ok(pc) || !ptr_ok(weap) || !fx || !fx->call_this) return;
    if (fme_weapon_is_rockit(weap)) return;
    if (!fme_weapon_has_ammo(pc, weap)) return;
    int should = rdsf(pc + 0xd50) >= rdsf(0x11cd158u + 4);
    uint32_t args[2] = {should ? 1u : 0u, 0};
    fx->call_this(0x9462c0u, pc, 2, args);   // PlayerCharacter::SelectDefaultAmmo
    if (should) wrsf(pc + 0xd50, 0.0f);
}

void fme_reload_swap_ammo(uint32_t pc) {
    if (!fme_reload_no_ammo_swap || !ptr_ok(pc)) return;
    uint32_t weap = fme_equipped_object(pc, 5);
    if (weap) fme_reload_swap_ammo_weapon(pc, weap);
}

// bDelayPostCombatLevelUp / bDelayPostCombatReputationPopup share this 3000 ms latch.
int fme_recent_combat(uint32_t pc) {
    uint32_t ms = rds32(0x11f6394u + 0x14);
    if (ptr_ok(pc) && rds8(pc + 0xdf0)) {
        fme_recent_combat_ms = ms;
        return 1;
    }
    return (uint32_t)(ms - fme_recent_combat_ms) < 3000u;
}

// The angle helpers the stuck-projectile check uses (Stewie's dAtan approximation, float inputs).
static double fme_datan(double value) {
    int sign = value < 0;
    if (sign) value = -value;
    int complement = value > 1.0;
    if (complement) value = 1.0 / value;
    int region = value > 0.2679491924311227;
    if (region) value = (value - 0.5773502691896257) / (1.0 + 0.5773502691896257 * value);
    double res = value;
    value *= value;
    res *= (1.6867629106 + value * 0.4378497304) / (1.6867633134 + value);
    if (region) res += 0.5235987755982989;
    if (complement) res = 1.5707963267948966 - res;
    return sign ? -res : res;
}

static double fme_vector_angle2d(float x, float y) {
    if (y == 0.0f) return x <= 0.0f ? 4.71238898038469 : 1.5707963267948966;
    double angle = fme_datan((double)(x / y));
    if ((double)y < 0.0) angle += 3.141592653589793;
    return angle;
}

static double fme_angle_between(float x, float y, float offset) {
    double angle = fme_vector_angle2d(x, y) - (double)offset;
    if (angle > -3.141592653589793) {
        if (angle > 3.141592653589793) angle = 6.283185307179586 - angle;
    } else {
        angle += 6.283185307179586;
    }
    return angle * 57.295779513;
}

// bNoDespawnVisibleStuckProjectiles: the replace-call at 0x9B8146. Either refresh the lifetime
// when the projectile is in the player's view, or keep the engine's Kill().
void fme_keep_stuck(uint32_t proj) {
    if (!fme_keep_stuck_proj || !ptr_ok(proj) || !fx || !fx->call_this) return;
    uint32_t pc = player();
    int in_view = 0;
    if (ptr_ok(pc)) {
        if (rds8(pc + 0x64b)) {
            uint32_t sg = rds32(0x11deb7cu), cam = ptr_ok(sg) ? rds32(sg + 0xac) : 0;
            if (ptr_ok(cam)) {
                uint32_t xy = gcalloc(1, 8);
                if (xy) {
                    uint32_t a[4] = {proj + 0x30, xy, xy + 4, fbits(0.0000099999997f)};
                    in_view = fx->call_this(0xa6fc50u, cam, 4, a) & 0xff;
                    gfree(xy);
                }
            }
        } else {
            uint32_t vt = rds32(pc), fn = ptr_ok(vt) ? rds32(vt + 0x2bc) : 0;
            float rotation = 0.0f;
            if (fn) {
                uint32_t zero = 0;
                fx->call_this(fn, pc, 1, &zero);
                rotation = (float)fpop(&(FMECall){.cpu = rt_cpu()});
            }
            float dx = rdsf(proj + 0x30) - rdsf(pc + 0x30);
            float dy = rdsf(proj + 0x34) - rdsf(pc + 0x34);
            in_view = fabs(fme_angle_between(dx, dy, rotation)) < 90.0;
        }
    }
    if (in_view) wrsf(proj + 0x158, 10.0f);
    else fx->call_this(0x9bc8f0u, proj, 0, NULL);   // Projectile::Kill
}

// bPowerArmorPreventsScreenBlood: the compare at 0x88E9D6. Skip the splatter when the hit is on
// the player and the hit part is already in power armor ([ebp-0x23]).
int fme_pa_screen_blood_skip(uint32_t target, uint32_t worn_pa) {
    return target != player() || worn_pa != 0;
}

// bArmorPreventsBloodDecals: the three blood decisions and the 0x9B6335 armor-penetrated flag.
int fme_armor_penetrated(float damage, uint32_t hit) {
    if (!(damage > rdsf(hit + 0x14))) return 0;
    wrs8(hit + 0x5b, (uint8_t)(rds8(hit + 0x5b) | 0x80));
    wrsf(hit + 0x14, damage);
    return 1;
}

int fme_armor_blood_skip(uint32_t bp, uint32_t ebx) {
    if (!rds32(bp - 0x98)) return 1;
    if (rds32(bp - 0x78) == 6) {   // kMaterialType_Organic
        uint32_t hit = rds32(ebx + 0x0c);
        if (ptr_ok(hit) && (int32_t)rds32(hit + 0x58) >= 0) {
            wrs32(bp - 0x8c, 0);   // clear the impact data set: no blood particles
            return 1;
        }
    }
    return 0;
}

int fme_armor_blood_env_skip(uint32_t ebx) {
    uint32_t hit = rds32(ebx + 0x0c);
    return !ptr_ok(hit) || (int32_t)rds32(hit + 0x58) >= 0;
}

int fme_armor_blood_weapon_skip(uint32_t material, uint32_t hit) {
    return material == 6 && ptr_ok(hit) && (int32_t)rds32(hit + 0x58) >= 0;
}

// bVatsExitKey: remember the MenuMode edge state at 0x86F3FC and act in PlayerCharacter::Update.
int fme_vats_exit_store(uint32_t pc) {
    uint32_t ig = rds32(0x11f35ccu);
    fme_vats_menu_pressed = 0;
    if (ig && fx && fx->call_this) {
        uint32_t a[2] = {0x0e, 1};   // MenuMode, isPressed
        fme_vats_menu_pressed = fx->call_this(0xa24660u, ig, 2, a) & 0xff;
    }
    fme_vats_controller_lt = rds8(0x11f35a8u + 6) != 0;   // bLeftTrigger
    return rdsf(pc + 0xe18) != 0.0f;   // pc->killCamTimer != 0
}

static void fme_vats_stop_cam(void) {
    uint32_t pc = player();
    if (!ptr_ok(pc) || !fx || !fx->call_this) return;
    uint32_t target = rds32(0x11f2250u);
    if (target && target == rds32(0x11f2320u) && ptr_ok(target)) {
        float ap = rdsf(target + 0x20);
        if (ap != 0.0f && rds8(target + 6) == 0 &&
            (rds32(0x11f2250u + 0x10) || rdsf(0x11f2250u + 0x18) != 0.0f)) {
            uint32_t fn = rds32(rds32(pc) + 0x33c);   // Actor::DamageActionPoints (vtable slot 0xCF)
            if (fn) fx->call_this(fn, pc, 1, (uint32_t[]){fbits(ap)});
        }
    }
    if (rds32(0x11f2250u + 0x3c)) {   // numKills: restore Grim Reaper's Sprint AP
        float mod = 0.0f;
        uint32_t weap = fme_equipped_object(pc, 5);
        if (!weap) weap = rds32(0x11ca278u);
        mod = fme_entrypoint_float(35, pc, weap, pc, mod);
        if (mod > 0.0f) fx->call_this(0x88b740u, pc, 2, (uint32_t[]){12, fbits(mod)});
        wrs32(0x11f2250u + 0x3c, 0);
    }
    fx->call_this(0x93e770u, pc, 2, (uint32_t[]){2, 0});   // PlayerCharacter::ForceEndKillcam
}

void fme_vats_exit_callback(void) {
    if (!fme_vats_exit_key) return;
    uint32_t pc = player();
    if (!ptr_ok(pc) || rds32(0x11f2258u) != 4 || rdsf(pc + 0xe18) > 0.0f) return;
    uint8_t mb[8] = {0};
    if (fme_mouse_buttons) fme_mouse_buttons(mb);
    if (!mb[1] && !fme_vats_menu_pressed && !fme_vats_controller_lt) return;
    if (fme_vats_menu_pressed) {
        uint32_t ig = rds32(0x11f35ccu);
        if (ig) wrs16(ig + 0x1b92, (uint16_t)(rds16(ig + 0x1b92) | 8));
    }
    if (fme_vats_exit_instant) {
        fme_vats_stop_cam();
    } else {
        for (int n = 0; n < 256 && rds32(0x11f2250u); n++) {
            uint32_t args[2] = {0x16, 0};
            fx->call_this(0x9c88a0u, 0x11f2250u, 2, args);   // VATS::Unclick
        }
    }
}

int fme_vats_skip_friendly(uint32_t actor) {
    if (!fme_vats_shift_filter || !ptr_ok(actor)) return 0;
    int shift = fme_key_down(42) || fme_key_down(54);
    return shift != fme_vats_hide_friendly && !compass_hostile(actor);
}

void fme_killcam_refresh(void) {
    if (fme_killcam_mask && fx && fx->call)
        fx->call(0x771700, 1, (uint32_t[]){1}); // HUDMainMenu::UpdateVisibilityState(RECALCULATE)
}

uint32_t fme_killcam_visibility(uint32_t flags) {
    uint32_t pc = fme_killcam_mask ? player() : 0;
    if (ptr_ok(pc) && rdsf(pc + 0xe18) != 0.0f) flags &= ~fme_killcam_mask;
    return flags;
}

// The camera uses IsDying(true). Burst fire uses IsDying(false) and can also target objects.
int fme_vats_target_dead(uint32_t action, int camera) {
    if (!(camera ? fme_vats_stop_follow : fme_vats_stop_burst) || !ptr_ok(action) || !fx || !fx->call_this) return 0;
    uint32_t ref = rds32(action + 0xc);
    if (!ptr_ok(ref) || (camera && !is_actor(ref))) return 0;
    uint32_t vt = rds32(ref), arg = camera != 0;
    uint32_t fn = ptr_ok(vt) ? rds32(vt + 0x22c) : 0;
    return fn && (fx->call_this(fn, ref, 1, &arg) & 0xff);
}

void fme_vats_disarm(uint32_t actor) {
    if (!fme_vats_dequeue_disarm || !ptr_ok(actor) || !fx || !fx->call_this ||
        !rds32(0x11f2258) || rds32(0x11f21cc) != actor) return;
    // VATSCameraData embeds the list head. Keep the current node in place and
    // recheck the promoted successor, including consecutive weapon shots.
    uint32_t node = 0x11f2250;
    while (ptr_ok(node)) {
        uint32_t action = rds32(node), next = rds32(node + 4);
        if (next && (!ptr_ok(next) || next == node)) break;
        if (!ptr_ok(action) || rds32(action + 0xc) != actor || rds32(action + 0x10) != UINT32_MAX) {
            node = next;
            continue;
        }
        fx->call_this(0x9c8870, action, 1, (uint32_t[]){1}); // deleting destructor
        wrs32(node, next ? rds32(next) : 0);
        if (!next) break;
        wrs32(node + 4, rds32(next + 4));
        vlist_free(next);
    }
}

uint32_t fme_casing_count(uint32_t weapon, uint32_t actor, float chance) {
    if (!ptr_ok(weapon) || !ptr_ok(actor) || !fx || !fx->call || !fx->call_this) return 0;
    int clip = 1;
    uint32_t process = rds32(actor + 0x68);
    uint32_t vt = ptr_ok(process) ? rds32(process) : 0;
    uint32_t fn = ptr_ok(vt) ? rds32(vt + 0x14c) : 0; // BaseProcess::GetAmmoInfo
    uint32_t ammo = fn ? fx->call_this(fn, process, 0, NULL) : 0;
    if (ptr_ok(ammo)) clip = (int32_t)rds32(ammo + 4);
    int rounds = rds8(weapon + 0x102);
    if (clip < rounds) rounds = clip;
    if (rounds <= 0) return 0;
    uint32_t rng = fx->call(0x476c00, 0, NULL), limit = 100, count = 0;
    if (!ptr_ok(rng)) return 0;
    for (int i = 0; i < rounds; i++)
        if (chance >= fx->call_this(0xaa5230, rng, 1, &limit)) count++;
    return count;
}

// The VATS menu has already populated its target list. Only kind 2 (projectile)
// needs the hit chance and its derived UI values refreshed on each body part.
void fme_itr_vats_projectile(uint32_t menu) {
    if (!fme_itr_vats_projectile_fix || !ptr_ok(menu) || !fx || !fx->call_this) return;
    uint32_t ref = rds32(0x11f21cc);
    if (!ptr_ok(ref)) return;
    uint32_t entry = fx->call_this(0x7f3c90, menu, 1, &ref);
    uint32_t target = ptr_ok(entry) ? rds32(entry) : 0;
    if (!ptr_ok(target) || rds32(target + 4) != 2) return;
    uint32_t node = target + 8;
    for (unsigned i = 0; ptr_ok(node) && i < 256; i++) {
        uint32_t part = rds32(node);
        if (!ptr_ok(part)) break;
        wrsf(part + 0x24, 1.0f);
        wrs8(part + 0x2d, 1);
        fx->call_this(0x7f1290, menu, 1, &node);
        fpop(&(FMECall){.cpu = rt_cpu()});
        node = rds32(node + 4);
    }
}

// ResetArmorRating has cleared the actor's own values. The high process
// also caches Damage Threshold (76) and Damage Resistance (18).
void fme_itr_reset_armor(uint32_t actor) {
    if (!fme_itr_armor_dtdr_fix || !ptr_ok(actor) || !rds32(actor + 0xc) || !fx || !fx->call_this) return;
    uint32_t process = rds32(actor + 0x68);
    if (!ptr_ok(process) || rds32(process + 0x28) != 0) return;
    fx->call_this(0x900780, process, 1, (uint32_t[]){76});
    fx->call_this(0x900780, process, 1, (uint32_t[]){18});
}

// The first case falls through and overwrites the Stimpak delay with the
// second item's GMST. Keep the live value already read by the game.
int fme_itr_keep_stimpak_delay(uint32_t caller, uint32_t slot) {
    return fme_itr_combat_item_timer_fix && caller == 0x9dab66 && slot == 0;
}

// JIP replaces just the 0x8000 flag update during missile initialization.
// Preserve existing bits unless the original request sets it on a projectile
// that pins limbs. The separate explosion flag update still runs.
int fme_jip_skip_missile_flag(uint32_t missile, uint32_t set) {
    if (!fme_jip_proj_impact_dmg || !ptr_ok(missile)) return 0;
    uint32_t base = rds32(missile + 0x20);
    return !(set & 0xff) || !ptr_ok(base) || !(rds8(base + 0x61) & 1);
}

// Track only bodies changed by this fix. Re-resolve the door by ID on each
// frame and walk its current scene graph before touching any body again.
typedef struct {
    uint32_t id, root, bodies[64];
    unsigned count;
    double until;
} ItrDoor;
static ItrDoor itr_doors[16];
static unsigned itr_door_count;

static uint32_t itr_door_root(uint32_t ref) {
    if (!ptr_ok(ref)) return 0;
    uint32_t base = rds32(ref + 0x20), data = rds32(ref + 0x64);
    return ptr_ok(base) && FORM_TYPE(base) == 28 && ptr_ok(data) ? rds32(data + 0x14) : 0;
}

static void itr_door_collision(ItrDoor *door, uint32_t obj, unsigned depth, int restore) {
    if (!ptr_ok(obj) || depth >= 32) return;
    uint32_t col = rds32(obj + 0x1c);
    uint32_t body = ptr_ok(col) ? rds32(col + 0x10) : 0;
    uint32_t hk = ptr_ok(body) ? rds32(body + 8) : 0;
    if (ptr_ok(hk)) {
        uint8_t flags = rds8(hk + 0x2d);
        unsigned i = 0;
        while (i < door->count && door->bodies[i] != hk) i++;
        int tracked = i < door->count;
        uint32_t vt = rds32(body), refresh = ptr_ok(vt) ? rds32(vt + 0xc4) : 0;
        if (refresh && (restore ? tracked && (flags & 0x40) :
                        !(flags & 0x40) && (tracked || door->count < sizeof door->bodies / sizeof *door->bodies))) {
            if (!tracked) door->bodies[door->count++] = hk;
            wrs8(hk + 0x2d, restore ? flags & ~0x40 : flags | 0x40);
            fx->call_this(refresh, body, 0, NULL);
        }
    }
    uint32_t vt = rds32(obj), as_node = ptr_ok(vt) ? rds32(vt + 0xc) : 0;
    if (!as_node || !fx->call_this(as_node, obj, 0, NULL)) return;
    uint32_t children = rds32(obj + 0xa0);
    unsigned n = rds16(obj + 0xa6);
    if (ptr_ok(children))
        for (unsigned i = 0; i < n; i++)
            itr_door_collision(door, rds32(children + i * 4), depth + 1, restore);
}

static int itr_door_moving(uint32_t ref) {
    uint32_t state = fx->call(0x47b250, 1, &ref);
    return state == 2 || state == 4;
}

void fme_itr_door_open(uint32_t ref) {
    if (!fme_itr_door_pinch || !fx || !fx->call || !fx->call_this || !fx->lookup_form ||
        itr_door_count == sizeof itr_doors / sizeof *itr_doors) return;
    uint32_t root = itr_door_root(ref), pc = player();
    if (!ptr_ok(root) || !ptr_ok(pc) || !rds32(pc + 0x40) || rds32(pc + 0x40) != rds32(ref + 0x40)) return;
    float dx = rdsf(pc + 0x30) - rdsf(ref + 0x30), dy = rdsf(pc + 0x34) - rdsf(ref + 0x34);
    if (dx * dx + dy * dy > (float)itr_door_distance * itr_door_distance) return;
    uint32_t id = FORM_ID(ref);
    if (!id) return;
    for (unsigned i = 0; i < itr_door_count; i++) if (itr_doors[i].id == id) return;
    if (fx->call_this(0x568e50, ref, 0, NULL) ||
        (fx->call_this(0x518080, rds32(ref + 0x20), 0, NULL) & 0xff) || !itr_door_moving(ref)) return;
    ItrDoor *door = &itr_doors[itr_door_count++];
    *door = (ItrDoor){.id = id, .root = root, .until = now_s() + itr_door_timeout / 1000.0};
    itr_door_collision(door, root, 0, 0);
}

static void itr_door_update(int reset) {
    if (!itr_door_count) return;
    double now = now_s();
    for (unsigned i = 0; i < itr_door_count;) {
        ItrDoor *door = &itr_doors[i];
        uint32_t ref = fx->lookup_form(door->id);
        if (itr_door_root(ref) == door->root) {
            int restore = reset || !fme_itr_door_pinch || now >= door->until || !itr_door_moving(ref);
            itr_door_collision(door, door->root, 0, restore);
            if (!restore) {
                i++;
                continue;
            }
        }
        *door = itr_doors[--itr_door_count];
    }
}

int fme_itr_owned_lock(uint32_t ref) {
    if (!fme_itr_lockpick_karma || !ptr_ok(ref) || !fx || !fx->call_this) return 0;
    uint32_t pc = player();
    return ptr_ok(pc) && (fx->call_this(0x5785e0, ref, 2, (uint32_t[]){pc, 1}) & 0xff);
}

// Only tighten a successful IsAnOwner result for doors without an explicit
// owner. The package must respect the loaded cell's NPC or faction owner.
int fme_itr_foreign_door(uint32_t door, uint32_t actor) {
    if (!fme_itr_door_ownership || !ptr_ok(door) || !ptr_ok(actor) || !fx || !fx->call_this) return 0;
    if (fx->call_this(0x567790, door, 0, NULL)) return 0;
    uint32_t cell = rds32(door + 0x40);
    if (!ptr_ok(cell) || rds8(cell + 0x26) < 5) return 0;
    uint32_t extra = fx->call_this(0x410220, cell + 0x28, 1, (uint32_t[]){0x21});
    uint32_t owner = ptr_ok(extra) ? rds32(extra + 0xc) : 0, base = rds32(actor + 0x20);
    if (!ptr_ok(owner) || !ptr_ok(base)) return 0;
    if (rds8(owner + 4) != 8) return FORM_ID(base) != FORM_ID(owner);
    uint32_t node = base + 0x5c;
    for (unsigned i = 0; ptr_ok(node) && i < 1024; i++, node = rds32(node + 4)) {
        uint32_t rank = rds32(node);
        if (!ptr_ok(rank)) break;
        if (rds32(rank) == owner) return 0;
    }
    return 1;
}

static int itr_save_title(const char *file, const char *title, char *out, size_t size) {
    if (!file || !*file || !title || !*title || strpbrk(file, "/\\:") || strlen(file) > 255) return 0;
    char win[400], path[1024], label[40];
    size_t len = strlen(file);
    snprintf(win, sizeof win, "C:\\Users\\Player\\Documents\\My Games\\FalloutNV\\Saves\\%s%s",
             file, len >= 4 && !strcasecmp(file + len - 4, ".fos") ? "" : ".fos");
    rt_host_path(win, path, sizeof path);
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) return 0;
    if (st.st_size >= 1048576) snprintf(label, sizeof label, "%.1f MB", st.st_size / 1048576.0);
    else if (st.st_size >= 1024) snprintf(label, sizeof label, "%.1f KB", st.st_size / 1024.0);
    else snprintf(label, sizeof label, "%lld B", (long long)st.st_size);
    int n = snprintf(out, size, "%s - %s", title, label);
    return n > 0 && (size_t)n < size;
}

void fme_itr_save_label(uint32_t tile, uint32_t save) {
    if (!fme_itr_save_size || !ptr_ok(tile) || !ptr_ok(save) || !fx || !fx->call_this) return;
    uint32_t file = rds32(save), title = rds32(save + 0x14);
    char text[512];
    if (!ptr_ok(file) || !ptr_ok(title) || !itr_save_title(gp(file), gp(title), text, sizeof text)) return;
    uint32_t value = gstrdup(text);
    if (value) {
        fx->call_this(0xa01350, tile, 3, (uint32_t[]){0x1005, value, 1});
        gfree(value);
    }
}

void fme_itr_post_load(void) {
    if (!fme_itr_music_reset || !fx || !fx->call) return;
    fx->call(0x8304a0, 0, NULL);
    fx->call(0x8304c0, 0, NULL);
    fx->call(0x830660, 0, NULL);
}

int fme_itr_skip_kill_xp(uint32_t target) {
    if (!fme_itr_kill_actor_xp_fix || !ptr_ok(target)) return 0;
    uint32_t pc = rds32(0x11dea3c);
    if (target == pc) return 1;
    uint32_t ls = rds32(target + 0x108);
    return ls == 1 || ls == 2;
}
int fme_itr_los_unsafe(uint32_t actor, uint32_t target) {
    if (!fme_itr_los_crash_fix) return 0;
    if (!ptr_ok(actor) || !ptr_ok(target)) return 1;
    if (!ptr_ok(rds32(actor + 0x40)) || !ptr_ok(rds32(target + 0x40))) return 1;
    uint32_t pc = rds32(0x11dea3c);
    if (actor == pc && !ptr_ok(rds32(0x11dea0c))) return 1;
    if (actor != pc && !ptr_ok(rds32(actor + 0x68))) return 1;
    return 0;
}

// NiAlphaProperty explicitly requests blending with bit 0. A mesh with
// shader flag 3 suppresses the material alpha test, but can still fade.
int fme_blend_required(uint32_t shader, uint32_t alpha) {
    if (!ptr_ok(shader)) return 0;
    return (ptr_ok(alpha) && (rds16(alpha + 0x18) & 1)) ||
           (!(rds32(shader + 0x24) & 8) && rdsf(shader + 0x28) < 1.f) ||
           rdsf(shader + 0x2c) < 1.f;
}

// The active render pass points to its geometry. Skip transparency
// multisampling for texture effects and NiParticles only.
int fme_suppress_tmsaa(void) {
    if (!fme_tex_effect && !fme_patch_particles) return 0;
    uint32_t pass = rds32(0x11f91e0), geometry = ptr_ok(pass) ? rds32(pass) : 0;
    if (!ptr_ok(geometry)) return 0;
    uint32_t shader = rds32(geometry + 0xa8);
    if (fme_tex_effect && ptr_ok(shader) && (rds32(shader + 0x24) & (1u << 22))) return 1;
    uint32_t vt = rds32(geometry), particles = ptr_ok(vt) ? rds32(vt + 0x30) : 0;
    return fme_patch_particles && particles && fx->call_this(particles, geometry, 0, NULL) != 0;
}

// Retain both translations, in local and world space. The engine updates
// the node immediately after centering it and again after restoration.
static _Thread_local struct {
    uint32_t node, local[3], world[3];
} viewmodel;

int fme_center_viewmodel(uint32_t node) {
    if (!fme_viewmodel_shake || !ptr_ok(node) || viewmodel.node || !rds8(0x11de9d1)) return 0;
    viewmodel.node = node;
    for (int i = 0; i < 3; i++) {
        viewmodel.local[i] = rds32(node + 0x58 + 4*i);
        viewmodel.world[i] = rds32(node + 0x8c + 4*i);
        wrs32(node + 0x58 + 4*i, 0);
        wrs32(node + 0x8c + 4*i, 0);
    }
    return 1;
}

int fme_align_viewmodel(uint32_t node) {
    if (!node || viewmodel.node != node) return 0;
    uint32_t pc = rds32(0x11dea3c), scene = rds32(0x11dea0c);
    uint32_t eye = ptr_ok(pc) ? rds32(pc + 0xe34) : 0;
    uint32_t camera = ptr_ok(scene) ? rds32(scene + 0xa0) : 0;
    if (ptr_ok(eye) && ptr_ok(camera) && !rds32(0x11f2258) &&
        !(fx->call_this(0x8a8870, pc, 0, NULL) & 0xff)) {
        for (int i = 0; i < 12; i += 4) wrs32(camera + 0x8c + i, rds32(eye + 0x8c + i));
    }
    return 1;
}

void fme_restore_viewmodel(uint32_t node) {
    if (!node || viewmodel.node != node) return;
    for (int i = 0; i < 3; i++) {
        wrs32(node + 0x58 + 4*i, viewmodel.local[i]);
        wrs32(node + 0x8c + 4*i, viewmodel.world[i]);
    }
    viewmodel.node = 0;
}

// The engine already consumed the variable-length count. Advance only over
// complete ActorCause entries in the current BGSLoadGameBuffer chunk. If the
// layout can't be verified, leave both the count and cursor to the engine.
uint32_t fme_actor_cause_count(uint32_t buffer, uint32_t count) {
    if (!fme_actor_cause || !count || !ptr_ok(buffer)) return count;
    uint32_t manager = rds32(0x11ddf38);
    if (!ptr_ok(manager)) return count;
    uint32_t stride = rds8(manager + 0x248) < 8 ? 40 : 42;
    uint32_t end = rds32(buffer + 8), pos = rds32(buffer + 12);
    if (pos > end || count > (end - pos) / stride) return count;
    wrs32(buffer + 12, pos + count * stride);
    return 0;
}

// The secondary BSTimer at HUDMainMenu+0x224 is used by the weapon HUD.
// The main BSTimer and the other menu timers keep their original pacing.
int fme_weapon_timer_site(uint32_t timer) {
    if (!fme_weapon_timer) return 0;
    uint32_t hud = rds32(0x11d96c0);
    return ptr_ok(hud) && timer == hud + 0x224;
}

int fme_vats_refresh(uint32_t menu) {
    return ptr_ok(menu) && rds8(menu + 0xf8);
}

void fme_sync_muzzle_light(uint32_t flash) {
    if (!fme_muzzle_light || !ptr_ok(flash)) return;
    uint32_t light = rds32(flash + 0x10);
    if (!ptr_ok(light)) return;
    // NiAVObject's application-culled bit is the inverse of flash activity.
    uint8_t flags = rds8(light + 0x30);
    wrs8(light + 0x30, (flags & ~1u) | !rds8(flash));
}

// External emittance. Keep the climate's explicit weather when possible.
// During a transition only reuse the saved pointer if Sky still owns it.
uint32_t fme_emittance_weather(uint32_t weather) {
    if (weather) return emittance_weather = weather;
    uint32_t sky = rds32(0x11dea20);
    uint32_t current = ptr_ok(sky) ? rds32(sky + 0x10) : 0;
    if (!emittance_weather) emittance_weather = current;
    return current;
}

int fme_emittance_colors(uint32_t sky, uint32_t args) {
    uint32_t out = rds32(args), weather = rds32(args + 4);
    uint32_t from = rds32(args + 16), to = rds32(args + 20);
    if (!ptr_ok(out) || !ptr_ok(weather) || !ptr_ok(sky) || !ptr_ok(from) || !ptr_ok(to)) return 0;
    uint32_t i = rds32(from), j = rds32(to);
    if (i >= 6 || j >= 6) return 0;
    if (!emittance_weather) emittance_weather = weather;
    uint32_t other = emittance_weather == rds32(sky + 0x10) || emittance_weather == rds32(sky + 0x14)
                     ? emittance_weather : weather;
    // TESWeather color group 4 contains six packed time-of-day colors.
    wrs32(out,      rds32(weather + 0x168 + 4*i));
    wrs32(out + 4,  rds32(weather + 0x168 + 4*j));
    wrs32(out + 8,  rds32(other + 0x168 + 4*i));
    wrs32(out + 12, rds32(other + 0x168 + 4*j));
    return 1;
}

int fme_emittance_material(uint32_t shader, uint32_t material) {
    if (!ptr_ok(shader) || !(rds32(shader + 0x24) & 0x20000000)) return 0;
    uint32_t sky = rds32(0x11dea20);
    float slot = truncf(rdsf(shader + 0x30));
    if (!ptr_ok(sky) || !isfinite(slot) || (slot < 0 && !ptr_ok(material))) return 0;
    // A negative sky color index applies the material's emissive multiplier.
    float scale = slot < 0 ? rdsf(material + 0x40) : 1.f;
    uint32_t rgb = sky + 0x3c + 12 * (uint32_t)fminf(fabsf(slot), 9.f);
    for (unsigned i = 0; i < 12; i += 4) wrsf(0x1202010 + i, scale * rdsf(rgb + i));
    wrsf(0x120201c, fminf(rdsf(shader + 0x28), 1.f));
    return 1;
}

// Use the game's own image-space renderer. The two hooks in the frame
// renderer move DoF ahead of the viewmodel, then disable the duplicate pass.
void fme_render_dof(uint32_t renderer, uint32_t args) {
    if (!rds8(0x12023d4)) return;
    uint32_t targets[] = {rds32(args), rds32(args + 4)};
    fx->call_this(0x875e40, renderer, 2, targets);
    uint32_t manager = rds32(0x11f91ac);
    if (!manager) return;
    uint32_t effect[] = {4, rds32(0x11f4748), targets[1], targets[1], 0, 1};
    fx->call_this(0xb97550, manager, 6, effect);
}

void fme_render_image_space(uint32_t renderer, uint32_t args) {
    uint32_t pass[] = {rds32(args), rds32(args + 4), rds32(args + 8), rds32(args + 12)};
    uint8_t enabled = rds8(0x12023d4);
    wrs8(0x12023d4, 0);
    fx->call_this(0x875fd0, renderer, 4, pass);
    wrs8(0x12023d4, enabled);
}

double fme_hold_elapsed(double total, float delta, float scale) {
    if (!fme_real_hold || !(scale > 0) || !isfinite(scale)) return total;
    double adjusted = total - delta + (double)delta / scale;
    return isfinite(adjusted) && adjusted <= 3.402823466e38 ? adjusted : total;
}

uint32_t fme_hit_weapon(uint32_t victim) {
    if (!fme_kill_source || !ptr_ok(victim)) return 0;
    uint32_t process = rds32(victim + 0x68);
    if (!ptr_ok(process) || rds32(process + 0x28) > 1) return 0;
    uint32_t hit = rds32(process + 0x240);
    return ptr_ok(hit) ? rds32(hit + 0x30) : 0;
}

double fme_tweak_value(char *key) {
    char *section = strchr(key, ':');
    if (!section) return 0;
    *section++ = 0;
    const char *file = stewie_path;
    ini_load_stewie();
    IniVal *v = ini_find(file, section, key, 0);
    return v ? strtod(v->val, NULL) : 0;
}
static int c_move_cell(const FMECall *c, double *r) {
    ARGS(4);
    uint32_t f = c->this_obj, cell = a[0].u;
    if (form_kind(cell, 65)) cell = rds32(cell + 0x38);
    if (!f || !form_kind(cell, 57)) return 1;
    uint32_t pos = fx->alloc(12);
    if (!pos) return 1;
    for (unsigned i = 0; i < 3; i++) wrsf(pos + 4 * i, a[i + 1].f);
    fx->call_this(0x575830, f, 1, &pos);
    fx->free(pos);
    if (cell != rds32(f + 0x40)) fx->call(0x573800, 3, (uint32_t[]){f, cell, rds32(cell + 0xc0)});
    *r = 1;
    return 1;
}
static uint32_t high_proc(uint32_t actor) {
    uint32_t p = is_actor(actor) ? rds32(actor + 0x68) : 0;
    return p && !rds32(p + 0x28) ? p : 0;
}
static int c_play_idle(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t proc = high_proc(c->this_obj), idle = a[0].u;
    uint32_t anim = proc ? rds32(proc + 0x1c0) : 0;
    if (anim && form_kind(idle, 72))
        fx->call_this(0x497f20, anim, 4, (uint32_t[]){idle, c->this_obj, rds8(idle + 0x38) & 63, 3});
    return 1;
}
static int c_travel_ref(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t actor = c->this_obj, proc = high_proc(actor), target = a[0].u;
    if (!proc || !target || rds32(actor + 0x108) == 3 || rds32(actor + 0x108) == 5) return 1;
    uint32_t from = rds32(actor + 0x40), to = rds32(target + 0x40);
    if (!from || !to || (from != to && ((rds8(from + 0x24) & 1) || rds32(from + 0xc0) != rds32(to + 0xc0)))) return 1;
    uint32_t vt = rds32(proc), current = fx->call_this(rds32(vt + 0x27c), proc, 0, NULL);
    if (current && rds8(current + 0x20) == 0x1a) return 1;
    uint32_t pkg = fx->alloc(0x8c);
    if (!pkg) return 1;
    fx->call_this(0x9ed030, pkg, 0, NULL);
    fx->call_this(0x9ed0d0, pkg, 3, (uint32_t[]){actor, 0, target});
    for (unsigned i = 0; i < 12; i += 4) wrs32(pkg + 0x80 + i, rds32(target + 0x30 + i));
    wrs32(pkg + 0x18, 0x30);
    uint32_t flags = (1u << 18) | (1u << 19) | (1u << 26);
    if (a[1].u & 1) flags |= 1u << 13;
    if (a[1].u & 2) flags |= 1u << 17;
    wrs32(pkg + 0x1c, rds32(pkg + 0x1c) | flags);
    fx->call_this(rds32(vt + 0x28), proc, 0, NULL);
    fx->call_this(rds32(rds32(actor) + 0x2f4), actor, 3, (uint32_t[]){pkg, 1, 1});
    return 1;
}
static int c_push_away(const FMECall *c, double *r) {
    ARGS(5);
    uint32_t actor = c->this_obj, proc = high_proc(actor);
    if (!proc) return 1;
    fx->call_this(0x66ef50, actor + 0xa4, 1, (uint32_t[]){10});
    float scale = 10 * fpop(c) * rdsf(0x11cea6c) + rdsf(0x11ce664);
    float offset = rdsf(0x11cf9c0);
    float force = (a[0].f * rdsf(0x11cfa20) + (signbit(a[0].f) ? -offset : offset)) * scale;
    uint32_t args[5] = {actor, 0, 0, 0, fbits(force)};
    for (unsigned i = 0; i < 3; i++)
        args[i + 1] = fbits(a[i + 1].f + (a[4].u ? 0 : rdsf(actor + 0x30 + 4 * i)));
    fx->call_this(rds32(rds32(proc) + 0x418), proc, 5, args);
    return 1;
}
static int c_detecting(const FMECall *c, double *r) {
    uint32_t actor = c->this_obj, proc = high_proc(actor), arr = 0;
    *r = 0;
    if (!proc) return 1;
    int pc = actor == player();
    uint32_t pm = 0x11e0e80, objects = rds32(pm + 8), i = rds32(pm + 0x14), end = rds32(pm + 0x24);
    if (pc && (!objects || end > rds16(pm + 12))) return 1;
    uint32_t n = pc ? 0 : rds32(proc + 0x260);
    while (pc ? i < end : n != 0) {
        uint32_t target, data;
        if (pc) {
            target = rds32(objects + i++ * 4);
            uint32_t p = high_proc(target);
            if (!p || target == actor) continue;
            data = fx->call_this(rds32(rds32(p) + 0x504), p, 2, (uint32_t[]){actor, 0});
        } else {
            data = rds32(n);
            target = data ? rds32(data) : 0;
            n = rds32(n + 4);
        }
        if (!data || !target || (int32_t)rds32(data + 8) <= 0) continue;
        uint32_t state = rds32(target + 0x108);
        if (state == 1 || state == 2) continue;
        if (!arr) arr = fme_arr_new(ARR_ARRAY, mod2(c));
        Val v = vform(target);
        fme_arr_push(arr, &v);
    }
    *r = arr;
    return 1;
}
static int c_toggle_sneak(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t p = player(), proc = high_proc(p), mover = p ? rds32(p + 0x190) : 0;
    if (!proc || !mover || rds32(p + 0x108) || rds32(p + 0x1ac) ||
        (rds8(p + 0x680) & 0x40) || rds8(proc + 0x13c)) return 1;
    uint32_t flags = rds32(mover + 0x94);
    if (!!(flags & 0x400) == !!a[0].u) return 1;
    flags ^= 0x400;
    fx->call_this(rds32(rds32(mover) + 12), mover, 1, &flags);
    fx->call_this(0x93ab30, p, 1, (uint32_t[]){a[0].u ? 10 : 11});
    return 1;
}
static double ease_in(const char *name, double t) {
    if (!strcasecmp(name, "quad")) return t * t;
    if (!strcasecmp(name, "cubic")) return t * t * t;
    if (!strcasecmp(name, "quart")) return t * t * t * t;
    if (!strcasecmp(name, "quint")) return t * t * t * t * t;
    if (!strcasecmp(name, "sine")) return 1 - cos(t * M_PI_2);
    if (!strcasecmp(name, "expo")) return t == 0 ? 0 : exp2(10 * (t - 1));
    if (!strcasecmp(name, "circ")) return 1 - sqrt(1 - t * t);
    return !strcasecmp(name, "linear") ? t : NAN;
}
static double easing(double t, const char *curve, unsigned mode) {
    double y = NAN;
    if (mode == 0) y = ease_in(curve, t);
    if (mode == 1) y = 1 - ease_in(curve, 1 - t);
    if (mode == 2) y = t < .5 ? ease_in(curve, 2*t) / 2 : 1 - ease_in(curve, 2-2*t) / 2;
    return isfinite(y) ? y : -1;
}
static int c_easing(const FMECall *c, double *r) {
    ARGS(3);
    *r = easing(a[0].f, a[1].s, a[2].u);
    return 1;
}
static int c_easing_alt(const FMECall *c, double *r) {
    static const char *const names[] = {"sine", "quad", "cubic", "quart", "quint", "circ", "expo"};
    ARGS(3);
    *r = a[1].u < sizeof names / sizeof *names ? easing(a[0].f, names[a[1].u], a[2].u) : -1;
    return 1;
}

typedef struct {
    uint32_t owner, flags;
    uint8_t mod;
    double remaining, duration;
    char name[128];
} VTimer;
typedef struct {
    uint32_t script, owner;
    uint8_t mod;
    char name[256];
} VCallback;
static VTimer timers[256];
static VCallback update_handlers[128], timer_handlers[128], click_handlers[128];
static unsigned nupdates, ntimers, ntimer_handlers, nclick_handlers, controls_down;
static void vnv_clear_callbacks(void) {
    ntimers = 0;
    controls_down = 0;
}
static int register_named(VCallback *handlers, unsigned *count, VCallback cb, int enable) {
    unsigned i = 0;
    for (; i < *count; i++) {
        VCallback *h = &handlers[i];
        if (cb.script == h->script && cb.owner == h->owner && cb.mod == h->mod && !strcasecmp(cb.name, h->name)) break;
    }
    if (enable && i == *count && i < 128) handlers[(*count)++] = cb;
    else if (!enable && i < *count) handlers[i] = handlers[--*count];
    return i < 128;
}
static int timer_register(const FMECall *c, double *r, int update) {
    ARGS(4);
    if (!form_kind(a[1].u, 17) || !a[2].s[0]) return 1;
    VCallback cb = {id_of(a[1].u), id_of(a[3].u), aux_mod(c, a[2].s)};
    snprintf(cb.name, sizeof cb.name, "%s", a[2].s);
    *r = register_named(update ? update_handlers : timer_handlers, update ? &nupdates : &ntimer_handlers, cb, a[0].u);
    return 1;
}
static int c_timer_handler(const FMECall *c, double *r) { return timer_register(c, r, 0); }
static int c_timer_update(const FMECall *c, double *r) { return timer_register(c, r, 1); }
static void timer_fire(VTimer timer) {
    Val args[] = {{.type = V_STR, .s = timer.name}, {.type = V_FORM, .form = timer.owner}};
    for (unsigned i = 0; i < ntimer_handlers; i++) {
        VCallback cb = timer_handlers[i];
        if (cb.mod != timer.mod || (cb.owner && cb.owner != timer.owner) || strcasecmp(cb.name, timer.name)) continue;
        fme_call_script_vals(0, cb.script, 0, args, 2);
    }
}
static int aux_timer(const FMECall *c, double *r, unsigned argc, int query) {
    ARGS(argc);
    uint32_t f = a[argc - 1].u, owner = id_of(f ? f : c->this_obj ? c->this_obj : player());
    if (argc == 2) *r = -1;
    if (!owner || !*a[0].s || strlen(a[0].s) >= sizeof timers[0].name) return 1;
    uint8_t mod = aux_mod(c, a[0].s);
    unsigned i = 0;
    for (; i < ntimers; i++)
        if (timers[i].owner == owner && timers[i].mod == mod && !strcasecmp(timers[i].name, a[0].s)) break;
    if (argc == 4) {
        double t = HAS(1) ? a[1].f : -1;
        if (i == ntimers && (i >= 256 || t < 0)) return 1;
        VTimer *timer = &timers[i];
        if (i == ntimers) {
            *timer = (VTimer){.owner = owner, .mod = mod, .flags = 7};
            strcpy(timer->name, a[0].s);
            ntimers++;
        }
        if (HAS(2)) timer->flags = a[2].u;
        if (t >= 0) timer->duration = t;
        timer->remaining = timer->duration;
        *r = 1;
    } else if (i < ntimers) {
        if (argc == 2) *r = query == 1 ? timers[i].duration - timers[i].remaining :
                             query == 2 ? timers[i].duration : timers[i].remaining;
        else {
            VTimer stopped = timers[i];
            timers[i] = timers[--ntimers];
            if (a[1].u) timer_fire(stopped);
            *r = 1;
        }
    }
    return 1;
}
static int c_timer_start(const FMECall *c, double *r) { return aux_timer(c, r, 4, 0); }
static int c_timer_stop(const FMECall *c, double *r) { return aux_timer(c, r, 3, 0); }
static int c_elapsed(const FMECall *c, double *r) { return aux_timer(c, r, 2, 1); }
static int c_duration(const FMECall *c, double *r) { return aux_timer(c, r, 2, 2); }
static int c_timer_left(const FMECall *c, double *r) { return aux_timer(c, r, 2, 0); }
static int c_click_handler(const FMECall *c, double *r) {
    ARGS(3);
    if (!form_kind(a[0].u, 17) || !*a[2].s) return 1;
    VCallback cb = {.script = id_of(a[0].u)};
    snprintf(cb.name, sizeof cb.name, "%s", a[2].s);
    *r = register_named(click_handlers, &nclick_handlers, cb, a[1].u);
    return 1;
}
void fme_vnv_click(uint32_t menu, uint32_t id, uint32_t tile) {
    if (!tile || !menu || !nclick_handlers) return;
    char name[256] = "";
    if (rds32(tile + 0x20)) snprintf(name, sizeof name, "%s", (char *)gp(rds32(tile + 0x20)));
    Val args[] = {vnum(rds32(menu + 0x20)), vnum(id), {.type = V_STR, .s = name}};
    for (unsigned i = 0; i < nclick_handlers; i++) {
        uint32_t filter = ui_tile(click_handlers[i].name), t = tile;
        if (!filter) continue;
        for (int depth = 0; t && depth < 64; depth++, t = rds32(t + 0x28))
            if (t == filter) {
                fme_call_script_vals(0, click_handlers[i].script, 0, args, 3);
                break;
            }
    }
}
void fme_vnv_settings(void) {
    if (atomic_load(&listeners) & (1u << SETTINGS_UPDATE))
        vqueue(SETTINGS_UPDATE, 0, 0, -1, 0, vnum(0), vnum(0), vnum(0));
}
static void timer_tick(double dt, double scaled, int menu) {
    // Remove expired timers before callbacks, which may restart a timer by name.
    // A callback can insert, remove or restart a timer.
    if (nupdates) {
        VTimer snapshot[256];
        unsigned count = ntimers;
        memcpy(snapshot, timers, count * sizeof *timers);
        for (unsigned i = 0; i < count; i++) {
            VTimer *t = snapshot + i;
            if ((t->flags & 32) || !(t->flags & (menu ? 1 : 2))) continue;
            double delta = t->flags & (menu ? 64 : 1024) ? dt : scaled;
            Val args[] = {{.type = V_STR, .s = t->name}, {.type = V_FORM, .form = t->owner}, vnum(delta)};
            for (unsigned j = 0; j < nupdates; j++) {
                VCallback cb = update_handlers[j];
                if (cb.mod == t->mod && (!cb.owner || cb.owner == t->owner) && !strcasecmp(cb.name, t->name))
                    fme_call_script_vals(0, cb.script, 0, args, 3);
            }
        }
    }
    VTimer expired[256];
    unsigned n = 0;
    for (unsigned i = 0; i < ntimers;) {
        VTimer *t = &timers[i];
        uint32_t flags = t->flags;
        i++;
        if ((flags & 32) || !(flags & (menu ? 1 : 2))) continue;
        double elapsed = flags & (menu ? 64 : 1024) ? dt : scaled;
        t->remaining -= flags & 4 ? elapsed : 1;
        if (t->remaining > 0) continue;
        expired[n++] = *t;
        if (flags & 16) t->remaining = t->duration;
        else timers[--i] = timers[--ntimers];
    }
    for (unsigned i = 0; i < n; i++) timer_fire(expired[i]);
}
static void poll_menu_selection(int menu);
static void vnv_refresh_nodes(void);
static void vnv_tick(double dt, int menu) {
    vnv_refresh_nodes();
    extern double fme_frame_seconds;
    int fme_control_pressed(int ctl);
    // JohnnyGuitar dispatches while the HUD processes a non-null reference.
    if (!menu && (atomic_load(&listeners) & (1u << CROSSHAIR))) {
        uint32_t im = rds32(0x11d8a80), ref = im ? rds32(im + 0xfc) : 0;
        if (ref)
            vqueue(CROSSHAIR, 0, ref, (int)id_of(rds32(ref + 0x20)), 1, vform(ref), vnum(0), vnum(0));
    }
    if (ntimers) timer_tick(dt, fme_frame_seconds, menu);
    if (atomic_load(&listeners) & ((1u << MOUSEOVER) | (1u << UI_DELTA) | (1u << SLEEP_WAIT)))
        poll_menu_selection(menu);
    if (!(atomic_load(&listeners) & ((1u << CONTROL_DOWN) | (1u << CONTROL_UP)))) return;
    unsigned mask = 0;
    pthread_mutex_lock(&vmu);
    for (int k = CONTROL_DOWN; k <= CONTROL_UP; k++) for (int i = 0; i < nvhandlers[k]; i++) {
        int n = vh[k][i].number;
        if (n == -1) mask = 0xfffffff;
        else if ((unsigned)n < 28) mask |= 1u << n;
    }
    pthread_mutex_unlock(&vmu);
    unsigned now = 0;
    for (unsigned i = 0; i < 28; i++) if ((mask & (1u << i)) && fme_control_pressed(i)) {
        now |= 1u << i;
        if (!(controls_down & (1u << i))) vqueue(CONTROL_DOWN, 0, 0, i, 1, vnum(i), vnum(0), vnum(0));
    }
    for (unsigned i = 0; i < 28; i++) if ((controls_down & ~now) & (1u << i))
        vqueue(CONTROL_UP, 0, 0, i, 1, vnum(i), vnum(0), vnum(0));
    controls_down = now;
}

static void nif_update(uint32_t block) {
    uint32_t data = gcalloc(1, 12);
    if (!data) return;
    fx->call_this(rds32(rds32(block) + 0xa4), block, 2, (uint32_t[]){data, 0});
    gfree(data);
}
static int c_set_nif_trans(const FMECall *c, double *r) {
    ARGS(6);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[4].u), a[0].s, 0);
    if (!b) return 1;
    for (unsigned i = 0; i < 3; i++) {
        float v = a[i + 1].f;
        if (a[5].u > 1) {
            v = 0;
            for (unsigned j = 0; j < 3; j++) v += rdsf(b + 0x68 + 4 * (3 * j + i)) * a[j + 1].f;
        }
        uint32_t t = b + 0x58 + i * 4;
        wrsf(t, a[5].u ? rdsf(t) + v : v);
    }
    nif_update(b);
    return 1;
}
// NetImmerse stores the three basis vectors consecutively. Script angles
// are pitch, roll and yaw in degrees, with Y as the lean axis.
static void nif_angles(uint32_t m, int inverse, double angles[3]) {
    double y = -rdsf(m + (inverse ? 24 : 8));
    angles[0] = atan2(rdsf(m + (inverse ? 28 : 20)), rdsf(m + 32)) * 180 / M_PI;
    angles[1] = asin(fmin(1., fmax(-1., y))) * 180 / M_PI;
    angles[2] = atan2(rdsf(m + (inverse ? 12 : 4)), rdsf(m)) * 180 / M_PI;
}
static void nif_rotate(uint32_t m, double x, double y, double z, int mode) {
    double cx = cos(x), sx = sin(x), cy = cos(y), sy = sin(y), cz = cos(z), sz = sin(z);
    double rot[] = {cy*cz, cy*sz, -sy,
                    sx*sy*cz-cx*sz, sx*sy*sz+cx*cz, sx*cy,
                    cx*sy*cz+sx*sz, cx*sy*sz-sx*cz, cx*cy};
    double result[9];
    for (unsigned i = 0; i < 9; i++) {
        unsigned col = i / 3, row = i % 3;
        if (mode == 1) {
            result[i] = 0;
            for (unsigned j = 0; j < 3; j++) result[i] += rdsf(m + 4 * (3*j + row)) * rot[3*col + j];
        } else result[i] = mode ? rot[3*row + col] : rot[i];
    }
    for (unsigned i = 0; i < 9; i++) wrsf(m + 4 * i, result[i]);
}
static int c_set_nif_rot(const FMECall *c, double *r) {
    ARGS(6);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[5].u), a[0].s, 0);
    if (!b || a[4].u > 3) return 1;
    const double rad = M_PI / 180;
    nif_rotate(b + 0x34, a[1].f * rad, a[2].f * rad, a[3].f * rad, a[4].u);
    nif_update(b);
    return 1;
}
static int c_get_nif_rot(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[2].u), a[0].s, 0);
    if (!b) return 1;
    double angles[3];
    nif_angles(b + (a[1].u & 1 ? 0x68 : 0x34), a[1].u & 2, angles);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    for (int i = 0; i < 3; i++) {
        Val v = vnum(angles[i]);
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
typedef struct {
    uint32_t id, applied, first_person;
    char target[128], name[128];
} NodeRequest;
static NodeRequest nodes[128];
static unsigned nnodes;
static void vnv_nodes_reset(void) {
    for (unsigned i = 0; i < nnodes; i++) nodes[i].applied = 0;
}
static uint32_t model_tree_load(uint32_t f, uint32_t skip_ref) {
    if (!ptr_ok(f)) return 0;
    if (FORM_TYPE(f) >= 58 && FORM_TYPE(f) <= 64) return nif_root(f);
    uint32_t m = fme_component(f, "TESModel"), loader = rds32(0x11c3b3c);
    uint32_t path = m ? rds32(m + 4) : 0;
    if (!path || !loader) return 0;
    return fx->call_this(0x447080, loader, 6, (uint32_t[]){path, 0, 1, 0, 0, skip_ref});
}
static uint32_t model_tree(uint32_t f) { return model_tree_load(f, 1u); }
static int insert_node(NodeRequest *req, uint32_t root) {
    if (!ptr_ok(root)) return 0;
    int above = req->name[0] == '^';
    const char *name = req->name + above;
    if (!*name || nif_find_block(root, name, 0)) return 0;
    uint32_t target = *req->target ? nif_find_block(root, req->target, 0) : root;
    if (!target || (above && target == root)) return 0;
    uint32_t parent = above ? rds32(target + 0x18) : target, index = 0;
    if (!ptr_ok(parent)) return 0;
    uint32_t vt = rds32(parent);
    if (!ptr_ok(vt) || !fx->call_this(rds32(vt + 12), parent, 0, NULL)) return 0;
    if (above) {
        uint32_t count, data = ni_children_data(parent, &count);
        while (index < count && rds32(data + 4 * index) != target) index++;
        if (index == count) return 0;
    }
    uint32_t str = gstrdup(name), handle = fx->call(0xa5b690, 1, &str);
    gfree(str);
    if (!handle) return 0;
    uint32_t node = fx->call(0xa5f030, 0, NULL);
    if (!node) return 0;
    wrs32(node + 8, handle);
    if (above) {
        fx->call_this(rds32(vt + 0xe0), parent, 2, (uint32_t[]){index, node});
        fx->call_this(rds32(rds32(node) + 0xdc), node, 2, (uint32_t[]){target, 1});
    } else fx->call_this(rds32(vt + 0xdc), parent, 2, (uint32_t[]){node, 1});
    nif_update(node);
    return 1;
}
// The player has two independent skeletons. ISControl's Bip01 Translate
// lives only on the first-person skeleton, which can load after the third.
static void refresh_player_node(NodeRequest *q, uint32_t third, uint32_t first) {
    if (q->applied != third) {
        q->applied = third;
        insert_node(q, third);
    }
    if (q->first_person != first) {
        q->first_person = first;
        if (first != third) insert_node(q, first);
    }
}
static void vnv_refresh_nodes(void) {
    if (!nnodes) return;
    uint32_t p = player();
    if (!p) return;
    uint32_t third = nif_root(p), first = vnv_root(p, 2);
    for (unsigned i = 0; i < nnodes; i++)
        if (nodes[i].id == id_of(p)) refresh_player_node(&nodes[i], third, first);
}
static int c_insert_node(const FMECall *c, double *r) {
    ARGS(22);
    if (!a[0].u || !(a[1].u & 1) || nnodes >= 128) return 1;
    char spec[256];
    fme_format(spec, sizeof spec, a[2].s, a + 3, given_args(a, 22) - 3);
    char *sep = strchr(spec, '|');
    if (sep) *sep++ = 0;
    NodeRequest q = {.id = id_of(a[0].u)};
    snprintf(q.target, sizeof q.target, "%s", sep ? spec : "");
    snprintf(q.name, sizeof q.name, "%s", sep ? sep : spec);
    if (!q.id || !*q.name) return 1;
    for (unsigned i = 0; i < nnodes; i++)
        if (q.id == nodes[i].id && !strcasecmp(q.name, nodes[i].name)) return 1;
    if (a[1].u & 2) {
        if (a[0].u == player()) refresh_player_node(&q, nif_root(a[0].u), vnv_root(a[0].u, 2));
        else {
            q.applied = model_tree(a[0].u);
            insert_node(&q, q.applied);
        }
    }
    nodes[nnodes++] = q;
    *r = 1;
    return 1;
}
static int c_model_block(const FMECall *c, double *r) {
    ARGS(22);
    char name[256];
    fme_format(name, sizeof name, a[1].s, a + 2, given_args(a, 22) - 2);
    for (unsigned i = 0; i < nnodes; i++) {
        NodeRequest *q = &nodes[i];
        if (q->id == id_of(a[0].u) && !strcasecmp(q->name + (q->name[0] == '^'), name)) {
            *r = 1;
            return 1;
        }
    }
    *r = nif_find_block(model_tree(a[0].u), name, 0) != 0 ||
         (a[0].u == player() && nif_find_block(vnv_root(a[0].u, 2), name, 0));
    return 1;
}


static int c_read_threshold(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = a[0].u;
    if (form_kind(f, 0x5a) || (ptr_ok(f) && FORM_TYPE(f) >= 0x76 && FORM_TYPE(f) <= 0x78))
        *r = (int32_t)rds32(f + 0x18);
    return 1;
}
static int c_aux_from_array(const FMECall *c, double *r) {
    ARGS(3);
    Arr *arr = fme_arr(a[1].u);
    if (!arr || !*a[0].s) return 1;
    Aux *v = aux_find(c, a[0].s, aux_owner(c, &a[2]), 1);
    AuxVal *items = calloc(arr->n, sizeof *items);
    if (arr->n && !items) return 1;
    for (int i = 0; i < arr->n; ++i) {
        Val x = arr->el[i].v;
        if (x.type == V_FORM) items[i] = (AuxVal){AUX_REF, x.form};
        if (x.type == V_NUM) items[i] = (AuxVal){AUX_FLOAT, x.n};
        if (x.type == V_STR) items[i] = (AuxVal){AUX_STR, 0, strdup(x.s ? x.s : "")};
    }
    for (int i = 0; i < v->n; ++i) free(v->v[i].s);
    free(v->v);
    v->v = items;
    *r = v->n = arr->n;
    return 1;
}
static int c_nif_scale(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[1].u), a[0].s, 0);
    if (b) *r = rdsf(b + 0x64);
    return 1;
}
static int c_set_nif_scale(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[2].u), a[0].s, 0);
    if (b && isfinite(a[1].f)) { wrsf(b + 0x64, a[1].f); nif_update(b); }
    return 1;
}
static int c_nif_flag(const FMECall *c, double *r) {
    ARGS(4);
    uint32_t root = vnv_root(c->this_obj, a[3].u);
    uint32_t b = !*a[0].s || !strcmp(a[0].s,"%e") ? root : nif_find_block(root, a[0].s, 0);
    if (b && a[1].u < 32) {
        uint32_t flags = rds32(b + 0x30), bit = 1u << a[1].u;
        wrs32(b + 0x30, a[2].u ? flags | bit : flags & ~bit);
    }
    return 1;
}
static int c_nif_trans_out(const FMECall *c, double *r) {
    ARGS(6);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[5].u), a[0].s, 0);
    if (!b) return 1;
    for (unsigned i = 0; i < 3; ++i)
        if (ptr_ok(a[i+1].u)) wrsd(a[i+1].u + 8, rdsf(b + (a[4].u ? 0x8c : 0x58) + 4*i));
    *r = 1;
    return 1;
}
static int c_camera_movement(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t input = rds32(0x11f35cc);
    if (!input) return 1;
    float sensitivity = rdsf(0x11e0a70);
    for (int i = 0; i < 2; ++i) {
        double motion = (int32_t)rds32(input + 0x1b24 + i*4) * sensitivity;
        if (i && rds8(0x11e0a60)) motion = -motion;
        if (motion) *r = 1;
        if (ptr_ok(a[i].u)) wrsd(a[i].u + 8, motion);
    }
    return 1;
}
static int c_reload_models(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t actor = c->this_obj;
    int slot = HAS(0) ? (int)a[0].u : -1;
    if (!form_kind(actor, 0x3b) || slot > 19 || slot == 6) return 1;
    uint32_t process = rds32(actor + 0x68);
    if (!process || rds32(process + 0x28)) return 1;
    for (int view = 0; view <= (actor == player()); view++) {
        uint32_t biped = rds32(actor + (view ? 0x68c : 0x1b4));
        uint32_t root = vnv_root(actor, view + 1);
        if (!root || !biped || rds32(biped + 0x2b0) != actor) continue;
        for (int k = 0; k < 20; ++k) {
            if (k == 6 || (slot >= 0 && k != slot)) continue;
            uint32_t addr = biped + 0x34 + 16*k, node = rds32(addr);
            if (!node) continue;
            uint32_t parent = rds32(node + 0x18);
            wrs32(addr, 0);
            if (parent) fx->call_this(rds32(rds32(parent) + 0xe8), parent, 1, &node);
        }
        fx->call_this(0x606540, rds32(actor + 0x20), 3, (uint32_t[]){actor,biped,0});
        fx->call_this(0x4ac1e0, biped, 1, (uint32_t[]){0});
        nif_update(root);
    }
    return 1;
}
static uint32_t selected_tile(void) {
    uint32_t im = rds32(0x11d8a80);
    if (!im) return 0;
    uint32_t tile = rds32(im + 0xcc);
    return tile ? tile : rds32(im + 0xbc);
}
static int c_selected_id(const FMECall *c, double *r) {
    uint32_t tile = selected_tile(), trait = 0xfaa;
    uint32_t v = tile ? fx->call_this(FNV_TILE_GETVAL, tile, 1, &trait) : 0;
    *r = v ? rdsf(v + 8) : -1;
    return 1;
}
static int tile_label(const FMECall *c, double *r, int full) {
    char result[1024] = "";
    uint32_t t = selected_tile();
    for (int i = 0; t && i < 48; i++) {
        uint32_t p = rds32(t + 0x20);
        if (!p) break;
        char prev[1024];
        strcpy(prev, result);
        snprintf(result, sizeof result, "%s%s%s", (char *)gp(p), i ? "\\" : "", prev);
        if (!full) break;
        t = rds32(t + 0x28);
    }
    *r = fme_str_new(result, mod2(c));
    return 1;
}
static int c_tile_name(const FMECall *c, double *r) { return tile_label(c,r,0); }
static int c_tile_path(const FMECall *c, double *r) { return tile_label(c,r,1); }
static void poll_menu_selection(int menu) {
    static uint32_t prev, previous_menu;
    double id = 0;
    if (menu) c_active_menu(NULL, &id);
    uint32_t tile = menu ? selected_tile() : 0;
    if (id == 1012 && previous_menu != 1012) vqueue(SLEEP_WAIT,0,0,0,1,vnum(0),vnum(0),vnum(0));
    if (id && tile && (tile != prev || previous_menu != id)) {
        double index = -1;
        c_selected_id(NULL, &index);
        enum VEvent event = rds32(rds32(0x11d8a80)+0xcc) ? MOUSEOVER : UI_DELTA;
        vqueue(event,0,0,(int)id,2,vnum(id),vnum(index),vnum(0));
    }
    prev = tile;
    previous_menu = (uint32_t)id;
}


static int improved_recipes;
static int c_improved_recipes(const FMECall *c, double *r) {
    improved_recipes = 1;
    return 1;
}
void fme_recipe_quantity(void) {
    // The game's ingredient checks reduce this initial cap to the actual limit.
    if (improved_recipes) wrs32(0x11d8ea8, INT32_MAX);
}
static int c_edid(const FMECall *c, double *r) {
    const char *fme_edid_of(uint32_t);
    ARGS(1);
    uint32_t f = a[0].u ? a[0].u : c->this_obj;
    *r = fme_str_new(f ? fme_edid_of(id_of(f)) : "", mod2(c));
    return 1;
}
static int c_overweight(const FMECall *c, double *r) {
    uint32_t p = player();
    if (p) *r = !!(fx->call_this(0x954cc0, p, 0, NULL) & 255);
    return 1;
}
static int c_remap(const FMECall *c, double *r) {
    ARGS(5);
    double width = a[2].f - a[1].f;
    *r = a[3].f + (width ? (a[0].f - a[1].f) / width * (a[4].f - a[3].f) : 0);
    return 1;
}
static int c_perk_browser(const FMECall *c, double *r) {
    ARGS(2);
    if (rds32(0x11d9fdc)) return 1;
    fx->call(0x706270, 0, NULL);
    uint32_t menu = rds32(0x11d9fdc);
    if (!menu) return 1;
    if (HAS(0) && (int)a[0].u >= 0) wrs32(menu + 0x60, a[0].u);
    wrs32(menu + 0x5c, 0);
    fx->call_this(0x785830, menu, 1, (uint32_t[]){1});
    uint32_t back = rds32(menu + 0x4c), title = rds32(menu + 0x2c);
    if (back) ui_setf(fx->call_this(FNV_TILE_GETVAL, back, 1, (uint32_t[]){0xfa3}), 0);
    if (title && a[1].s[0]) {
        uint32_t v = fx->call_this(FNV_TILE_GETVAL, title, 1, (uint32_t[]){0xfc4});
        uint32_t g = gstrdup(a[1].s);
        if (v) fx->call_this(0xa0a300, v, 2, (uint32_t[]){g,1});
        gfree(g);
    }
    *r = 1;
    return 1;
}
// The stock manager owns eight fonts and a flag at 0x20. Its allocation
// is extended at creation. Only use extra slots on a hooked manager.
static uint32_t extended_fonts;
void fme_extend_fonts(uint32_t manager) {
    extended_fonts = manager;
    if (manager) memset(gp(manager + 0x24), 0, 80 * sizeof(uint32_t));
}
static int c_font_file(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t manager = rds32(0x11f33f8), id = a[0].u;
    if (!manager || !id || id == 9 || id > 89 || !a[1].s[0] || strstr(a[1].s, "..")) return 1;
    uint32_t slot = manager + (id - 1)*4;
    if (id > 8 && extended_fonts != manager) return 1;
    uint32_t old = rds32(slot);
    if (old && rds32(old+4) && !strcasecmp(gp(rds32(old+4)), a[1].s)) { *r = 1; return 1; }
    uint32_t info = gcalloc(1,0x54), path = gstrdup(a[1].s);
    fx->call_this(0xa12020,info,3,(uint32_t[]){id,path,1});
    if (rds32(info+0x38)) { wrs32(slot,info); *r = 1; }
    return 1;
}
uint8_t fme_weapon_mod_flags(uint32_t actor);
static unsigned mod_slot(uint32_t weapon, unsigned type, unsigned mask) {
    if (form_kind(weapon, 40))
        for (unsigned i = 0; i < 3; i++)
            if ((mask & (1u << i)) && rds32(weapon+0x350+4*i) && rds32(weapon+0x180+4*i) == type) return i+1;
    return 0;
}
static int c_mod_type(const FMECall *c,double *r) {
    ARGS(2);
    *r = mod_slot(optional_base(c,a[0].u),a[1].u,7);
    return 1;
}
static int c_equipped_mod(const FMECall *c,double *r) {
    ARGS(1);
    uint32_t p = c->this_obj;
    if (is_actor(p)) *r = !!mod_slot(fme_equipped_object(p,5),a[0].u,fme_weapon_mod_flags(p));
    return 1;
}
static int c_has_scope(const FMECall *c,double *r) {
    uint32_t p = c->this_obj, w = is_actor(p) ? fme_equipped_object(p,5) : 0;
    if (w && (rds8(w + 0x100) & 4))
        *r = !(rds32(w+0x12c) & 0x2000) ? 1 : mod_slot(w,14,fme_weapon_mod_flags(p)) ? 2 : 0;
    return 1;
}
static int c_shots_sec(const FMECall *c,double *r) {
    ARGS(1);
    uint32_t w = optional_base(c,a[0].u);
    if (form_kind(w,40)) *r = rdsf(w+0x134)*rdsf(w+0x130);
    return 1;
}
static int c_weapon_bit(const FMECall *c,double *r) {
    ARGS(3);
    uint32_t w = optional_base(c,a[2].u), i = a[0].u;
    if (!form_kind(w,40) || i >= 40) return 1;
    uint32_t addr = i < 8 ? w+0x100 : w+0x12c+(i-8)/8, bit = 1u << (i%8);
    wrs8(addr,a[1].u ? rds8(addr)|bit : rds8(addr)&~bit);
    *r = 1;
    return 1;
}
static int c_angles_out(const FMECall *c,double *r) {
    ARGS(4);
    if (refr_ok(c->this_obj)) for (unsigned i=0;i<3;i++)
        if (ptr_ok(a[i].u)) wrsd(a[i].u+8,rdsf(c->this_obj+0x24+4*i)*180/M_PI);
    return 1;
}
static int c_angles_in(const FMECall *c,double *r) {
    ARGS(4);
    if (refr_ok(c->this_obj)) for (unsigned i=0;i<3;i++) {
        uint32_t addr = c->this_obj+0x24+4*i;
        if (isfinite(a[i].f)) wrsf(addr,a[i].f*M_PI/180 + (a[3].u == 2 ? rdsf(addr):0));
    }
    return 1;
}


int fme_remove_scope_path(const FMECall *, double *);
static int c_has_setting(const FMECall *c, double *r) {
    ARGS(2);
    *r = cached_setting(c,a[0].s,a[1].s) != NULL;
    return 1;
}
static int c_weapon_mod_value(const FMECall *c, double *r) {
    ARGS(3);
    if (form_kind(a[0].u,40) && a[1].u >= 1 && a[1].u <= 3)
        wrsf(a[0].u + 0x18c + 4*(a[1].u-1),a[2].f);
    return 1;
}
static int c_refresh_anims(const FMECall *c, double *r) {
    if (!is_actor(c->this_obj)) return 1;
    uint32_t process = rds32(c->this_obj+0x68);
    if (process && !rds32(process+0x28)) {
        uint32_t anim = rds32(process+0x1c0);
        if (anim) fx->call_this(0x499240,anim,1,(uint32_t[]){0});
    }
    return 1;
}
static int c_rename_block(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t b = nif_find_block(vnv_root(c->this_obj, a[2].u),a[0].s,0);
    if (b && *a[1].s) {
        uint32_t s = gstrdup(a[1].s), name = fx->call(0xa5b690,1,&s);
        gfree(s);
        if (name) { wrs32(b+8,name); *r = 1; }
    }
    return 1;
}
static uint32_t ni_clone(uint32_t obj) {
    if (!ptr_ok(obj) || !fx || !fx->call_this) return 0;
    uint32_t cp = gcalloc(1, 0x40u);
    if (!cp) return 0;
    uint32_t one = 0x3F800000u;
    fx->call_this(0x004AD050u, cp, 1, &one);
    uint32_t cloned = fx->call_this(0x00A5D2C0u, obj, 1, &cp);
    fx->call_this(0x004AD270u, cp, 0, NULL);
    gfree(cp);
    return ptr_ok(cloned) ? cloned : 0;
}
static void attach_push_root(uint32_t *roots, int *n, int cap, uint32_t r) {
    if (!ptr_ok(r) || *n >= cap) return;
    for (int i = 0; i < *n; i++) if (roots[i] == r) return;
    roots[(*n)++] = r;
}
static int c_attach_model(const FMECall *c, double *r) {
    ARGS(22);
    uint32_t loader = rds32(0x11c3b3c);
    if (!loader) return 1;
    char spec[512];
    fme_format(spec, sizeof spec, a[2].s, a + 3, given_args(a, 22) - 3);
    char *path = strchr(spec, '|');
    const char *node_name = NULL;
    if (path) { *path++ = 0; node_name = spec; } else path = spec;
    if (!*path || strstr(path, "..")) return 1;
    uint32_t roots[10];
    int nroots = 0;
    if (a[0].u == player()) attach_push_root(roots, &nroots, 10, vnv_root(a[0].u, 2));
    else if (form_kind(a[0].u, 40)) {
        attach_push_root(roots, &nroots, 10, model_tree_load(a[0].u, 0u));
        for (unsigned i = 0; i < 8; i++) {
            uint32_t st = rds32(a[0].u + 0x250u + 4u * i);
            if (form_kind(st, 0x20)) attach_push_root(roots, &nroots, 10, model_tree_load(st, 0u));
        }
    } else attach_push_root(roots, &nroots, 10, model_tree_load(a[0].u, 0u));
    if (!nroots) return 1;
    uint32_t g = gstrdup(path);
    uint32_t model = fx->call_this(0x447080, loader, 6, (uint32_t[]){g, 0, 1, 0, 0, 0});
    gfree(g);
    if (!ptr_ok(model)) return 1;
    uint32_t mname_ptr = rds32(model + 8u);
    const char *mname = ptr_ok(mname_ptr) ? (const char *)gp(mname_ptr) : NULL;
    int ok = 0;
    for (int ri = 0; ri < nroots; ri++) {
        uint32_t root = roots[ri];
        if (node_name && *node_name) root = nif_find_block(root, node_name, 0);
        if (!ptr_ok(root) || root == model) continue;
        uint32_t rvt = rds32(root);
        if (!ptr_ok(rvt) || !fx->call_this(rds32(rvt + 12u), root, 0, NULL)) continue;
        if (a[1].u & 1) {
            if (mname && *mname && nif_find_block(root, mname, 0)) { ok = 1; continue; }
            uint32_t child = ni_clone(model);
            if (!child && !rds32(model + 0x18u)) child = model;
            if (!ptr_ok(child) || child == root || rds32(child + 0x18u)) continue;
            int cyc = 0;
            for (uint32_t t = root; ptr_ok(t); t = rds32(t + 0x18u))
                if (t == child) { cyc = 1; break; }
            if (cyc) continue;
            fx->call_this(rds32(rvt + 0xdcu), root, 2, (uint32_t[]){child, 1u});
            nif_update(root);
            ok = 1;
        } else {
            uint32_t child = (rds32(model + 0x18u) == root) ? model : (mname && *mname ? nif_find_block(root, mname, 0) : 0);
            if (ptr_ok(child) && rds32(child + 0x18u) == root) {
                fx->call_this(rds32(rvt + 0xe8u), root, 1, &child);
                nif_update(root);
                ok = 1;
            }
        }
    }
    *r = ok;
    return 1;
}
static uint32_t optics_shape(const FMECall *c,const char *name) {
    uint32_t shape = nif_find_block(vnv_root(c->this_obj,2),name,0);
    if (!shape) shape = nif_find_block(vnv_root(c->this_obj,1),name,0);
    return shape && (rds32(shape)==0x109cd44 || rds32(shape)==0x109d454) ? shape : 0;
}
static int c_material_value(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t shape = optics_shape(c,a[0].s), mat = shape ? rds32(shape+0xa4) : 0;
    static const unsigned offsets[] = {0x1c,0x20,0x24,0x28,0x2c,0x30,0x38,0x3c,0x40};
    if (mat && rds32(mat)==0x109d6c4 && a[1].u<9 && a[2].f>=0) {
        wrsf(mat+offsets[a[1].u],a[2].f);
        wrs32(mat+0x44,rds32(mat+0x44)+1);
    }
    return 1;
}
static int c_texture_key(const FMECall *c, double *r) {
    ARGS(4);
    uint32_t shape = optics_shape(c,a[0].s), tex = shape ? rds32(shape+0xb0) : 0;
    if (!tex || rds32(tex)!=0x109c514 || a[1].u>=256) return 1;
    uint32_t ctrl = rds32(tex+12);
    for (unsigned i=0;ctrl && i<a[1].u;i++) ctrl=rds32(ctrl+0x30);
    if (!ctrl || rds32(ctrl)!=0x1098184) return 1;
    uint32_t interp = rds32(ctrl+0x34);
    if (!interp || rds32(interp)!=0x1096f34) return 1;
    uint32_t data = rds32(interp+0x10);
    if (!data || rds32(data)!=0x102dabc || a[2].u>=rds32(data+8)) return 1;
    uint32_t keys = rds32(data+12), stride = rds8(data+0x14);
    if (keys && stride>=8) wrsf(keys+stride*a[2].u+4,a[3].f);
    return 1;
}
static float near_distance;
static int c_clip_distance(const FMECall *c, double *r) {
    ARGS(1);
    if (isfinite(a[0].f)) { near_distance = fmaxf(0,a[0].f); *r = 1; }
    return 1;
}
// Only the SetViewFrustum call should see the adjusted projection.
static _Thread_local struct { uint32_t camera, frustum, ratio, plane; } saved_view;
void fme_restore_frustum(void) {
    if (!saved_view.camera) return;
    wrs32(saved_view.camera + 0xfc, saved_view.ratio);
    wrs32(saved_view.frustum + 16, saved_view.plane);
    saved_view.camera = 0;
}
void fme_viewmodel_frustum(uint32_t camera,uint32_t frustum) {
    if (!camera || !frustum || near_distance<=0) return;
    saved_view.camera = camera;
    saved_view.frustum = frustum;
    saved_view.ratio = rds32(camera + 0xfc);
    saved_view.plane = rds32(frustum + 16);
    float distance = fmaxf(0.001f,near_distance);
    wrsf(frustum+16,distance);
    wrsf(camera+0xfc,rdsf(frustum+20)/distance);
}


// ---- Phase 6C native handlers ----
static uint32_t fme_phase6c_temp(uint32_t size, int *from_fx) {
    *from_fx = 0;
    if (fx && fx->alloc) {
        uint32_t p = fx->alloc(size);
        if (p) {
            *from_fx = 1;
            return p;
        }
    }
    return gcalloc(1, size);
}
static void fme_phase6c_temp_free(uint32_t p, int from_fx) {
    if (!p) return;
    if (from_fx) {
        if (fx && fx->free) fx->free(p);
    } else
        gfree(p);
}
static int fme_phase6c_node_is(uint32_t node, uint32_t fn) {
    if (!ptr_ok(node)) return 0;
    uint32_t vt = rds32(node);
    if (!ptr_ok(vt)) return 0;
    return rds32(vt + 0x0cu) == fn;
}
static int fme_phase6c_rtti_has(uint32_t obj, uint32_t want) {
    uint32_t vt = rds32(obj);
    if (!ptr_ok(vt)) return 0;
    uint32_t rtti = rds32(vt);
    if (rtti >= 0x00400000u && rtti < 0x00f00000u) {
        uint32_t fn = rds32(vt + 8u);
        if (ptr_ok(fn) && fx && fx->call_this) rtti = fx->call_this(fn, obj, 0, NULL);
        else rtti = 0;
    }
    for (int i = 0; i < 32 && ptr_ok(rtti); i++) {
        if (rtti == want) return 1;
        uint32_t next = rds32(rtti + 4u);
        if (!ptr_ok(next) || next == rtti) break;
        rtti = next;
    }
    return 0;
}
void fme_vm_eye_offset(uint32_t pv) {
    if (!ptr_ok(pv)) return;
    uint32_t ssn = rds32(0x011F91C8u);
    if (!ptr_ok(ssn)) return;
    for (unsigned i = 0; i < 3; i++) {
        float off = rdsf(ssn + 0x1E4u + 4u * i), cur = rdsf(pv + 4u * i);
        if (!isfinite(off) || !isfinite(cur)) continue;
        wrsf(pv + 4u * i, cur + off);
    }
}
static void fme_vm_lights_walk(uint32_t node, unsigned depth, const float off[3]) {
    if (!ptr_ok(node) || depth >= 32) return;
    if (!fme_phase6c_node_is(node, 0x6815C0u)) return;
    uint32_t data = rds32(node + 0xA0u);
    uint32_t count = rds16(node + 0xA6u);
    if (!count) count = rds16(node + 0xA8u);
    if (!ptr_ok(data) || !count) return;
    if (count > 4096u) count = 4096u;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t child = rds32(data + 4u * i);
        if (!ptr_ok(child)) continue;
        if (fme_phase6c_node_is(child, 0x6815C0u)) {
            fme_vm_lights_walk(child, depth + 1u, off);
        } else if (fme_phase6c_rtti_has(child, 0x011F4A28u)) {
            for (unsigned j = 0; j < 3; j++) {
                float cur = rdsf(child + 0x8Cu + 4u * j);
                if (isfinite(cur)) wrsf(child + 0x8Cu + 4u * j, cur - off[j]);
            }
        }
    }
}
void fme_vm_offset_player_lights(void) {
    uint32_t pc = rds32(0x011DEA3Cu);
    if (!ptr_ok(pc)) return;
    uint32_t root = rds32(pc + 0x694u);
    if (!ptr_ok(root)) return;
    uint32_t ssn = rds32(0x011F91C8u);
    if (!ptr_ok(ssn)) return;
    float off[3];
    for (unsigned i = 0; i < 3; i++) {
        off[i] = rdsf(ssn + 0x1E4u + 4u * i);
        if (!isfinite(off[i])) return;
    }
    fme_vm_lights_walk(root, 0, off);
}
void fme_vm_culler_frustum(uint32_t culler) {
    if (!ptr_ok(culler)) return;
    uint32_t cam = rds32(culler + 0x0Cu);
    if (!ptr_ok(cam)) return;
    uint32_t dst = culler + 0x10u, src = cam + 0xDCu;
    for (unsigned i = 0; i < 7; i++) wrs32(dst + 4u * i, rds32(src + 4u * i));
    if (fx && fx->call_this) {
        uint32_t args[2] = {culler + 0x10u, cam + 0x64u};
        fx->call_this(0x00A74E10u, culler + 0x2Cu, 2, args);
    }
    wrs32(culler + 0x8Cu, 63u);
}
void fme_water_fog_size(uint32_t pw, uint32_t ph) {
    uint32_t w = rds32(0x011F9430u), h = rds32(0x011F9434u);
    if (w > 0x200u && h > 0x200u && w <= 4096u && h <= 4096u &&
        ptr_ok(pw) && ptr_ok(ph)) {
        wrs32(pw, w);
        wrs32(ph, h);
    }
}
uint32_t fme_high_res_screen_width(void) {
    if (!fme_high_res_screens) return 0;
    uint32_t w = rds32(0x011F9430u);
    return (w > 0x500u && w <= 4096u) ? w : 0;
}
typedef struct {
    float sunrise_begin, sunrise_end, sunset_begin, sunset_end, transition;
} FmeMoonTimes;
static float fme_moon_cache_f(uint32_t addr) {
    float v = rdsf(addr);
    return isfinite(v) ? v : 0.0f;
}
static FmeMoonTimes fme_moon_times(uint32_t sky) {
    FmeMoonTimes t;
    t.sunrise_begin = fme_moon_cache_f(0x011CA9E8u);
    t.sunrise_end = fme_moon_cache_f(0x011CA9ECu);
    t.sunset_begin = fme_moon_cache_f(0x011CA9F0u);
    t.sunset_end = fme_moon_cache_f(0x011CA9F4u);
    t.transition = fme_moon_cache_f(0x011CCEA8u);
    if (t.transition < 0) t.transition = 0;
    if (!t.sunrise_begin && !t.sunrise_end && !t.sunset_begin && !t.sunset_end) {
        t.sunrise_begin = t.sunrise_end = 6.0f;
        t.sunset_begin = t.sunset_end = 18.0f;
    }
    if (!t.sunrise_end && t.sunrise_begin) t.sunrise_end = t.sunrise_begin;
    if (!t.sunset_begin && t.sunset_end) t.sunset_begin = t.sunset_end;
    if (!t.sunset_end && t.sunset_begin) t.sunset_end = t.sunset_begin;
    (void)sky;
    return t;
}
static float fme_moon_trans_end(float begin, float end, float transition) {
    return (begin + end) * 0.5f + transition * 0.5f;
}
static float fme_moon_phase(uint32_t sky) {
    uint32_t climate = ptr_ok(sky) ? rds32(sky + 0x0Cu) : 0;
    if (!ptr_ok(climate)) return 0.0f;
    int phase_days = rds8(climate + 0x55u) & 0x3Fu;
    if (phase_days <= 0) return 0.0f;
    uint32_t days_global = rds32(0x011DE7B8u + 0x10u);
    float days = ptr_ok(days_global) ? rdsf(days_global + 0x24u) : 0.0f;
    if (!isfinite(days)) days = 0;
    double cycle = (double)phase_days * 8.0;
    double r = fmod((double)days, cycle);
    if (r < 0) r += cycle;
    return (float)(r / (double)phase_days);
}
static float fme_moon_phase_mult(float phase) {
    if (!fme_moonlight_phase) return 1.0f;
    if (phase > 4.25f && phase < 5.25f) return fme_moon_mult[0];
    if ((phase > 3.25f && phase < 4.25f) || (phase > 5.25f && phase < 6.25f)) return fme_moon_mult[1];
    if ((phase > 2.25f && phase < 3.25f) || (phase > 6.25f && phase < 7.25f)) return fme_moon_mult[2];
    if ((phase > 1.25f && phase < 2.25f) || (phase > 7.25f && phase < 8.25f) || phase < 0.25f)
        return fme_moon_mult[3];
    if (phase > 0.25f && phase < 1.25f) return fme_moon_mult[4];
    return 1.0f;
}
static float fme_phase6c_clamp(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}
static void fme_moon_zrot(uint32_t node, float angle) {
    if (!ptr_ok(node)) return;
    float c = cosf(angle), s = sinf(angle);
    wrsf(node + 0x34u, c);      wrsf(node + 0x38u, s);      wrsf(node + 0x3Cu, 0.0f);
    wrsf(node + 0x40u, -s);     wrsf(node + 0x44u, c);      wrsf(node + 0x48u, 0.0f);
    wrsf(node + 0x4Cu, 0.0f);   wrsf(node + 0x50u, 0.0f);   wrsf(node + 0x54u, 1.0f);
}
static float fme_cell_north(uint32_t cell) {
    float north = 0.0f;
    int got = 0;
    if (ptr_ok(cell) && (rds8(cell + 0x24u) & 1u) && fx && fx->call_this) {
        uint32_t type = 0x43u;
        uint32_t ex = fx->call_this(0x00410220u, cell + 0x28u, 1, &type);
        if (ptr_ok(ex)) {
            float v = rdsf(ex + 0x0Cu);
            if (isfinite(v)) { north = v; got = 1; }
        }
    }
    if (!got && ptr_ok(cell) && fx && fx->call_this) {
        fx->call_this(0x00555AD0u, cell, 0, NULL);
        double v = fpop(&(FMECall){.cpu = rt_cpu()});
        if (isfinite(v)) north = (float)v;
    }
    return north;
}
void fme_moonlight_rot(uint32_t light, uint32_t rot_ptr) {
    if (!ptr_ok(light)) return;
    uint32_t sky = rds32(0x011DEA20u);
    uint32_t moon = 0;
    uint32_t sun_rot = rot_ptr;
    int have_temp = 0, temp_from_fx = 0;
    if (ptr_ok(sky)) {
        moon = rds32(sky + 0x30u);
        if (!ptr_ok(moon)) moon = rds32(sky + 0x34u);
    }
    if (ptr_ok(sky) && ptr_ok(moon) && ptr_ok(rot_ptr)) {
        FmeMoonTimes t = fme_moon_times(sky);
        float hour = rdsf(sky + 0xECu);
        if (isfinite(hour) && (hour >= t.sunset_end || hour < t.sunrise_begin)) {
            uint32_t moon_node = rds32(moon + 0x08u);
            if (ptr_ok(moon_node)) {
                static const float krot[9] = {0.0f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
                float a[9], out[9];
                int ok = 1;
                for (unsigned i = 0; i < 9; i++) {
                    a[i] = rdsf(moon_node + 0x68u + 4u * i);
                    if (!isfinite(a[i])) ok = 0;
                }
                if (ok) {
                    for (unsigned r = 0; r < 3; r++) {
                        for (unsigned c = 0; c < 3; c++) {
                            float sum = 0.0f;
                            for (unsigned k = 0; k < 3; k++) sum += a[r * 3 + k] * krot[k * 3 + c];
                            out[r * 3 + c] = sum;
                        }
                    }
                    int finite = 1;
                    for (unsigned i = 0; i < 9; i++) if (!isfinite(out[i])) finite = 0;
                    if (finite) {
                        uint32_t tmp = fme_phase6c_temp(36u, &temp_from_fx);
                        if (tmp) {
                            for (unsigned i = 0; i < 9; i++) wrsf(tmp + 4u * i, out[i]);
                            sun_rot = tmp;
                            have_temp = 1;
                        }
                    }
                }
            }
        }
    }
    uint32_t arg = sun_rot;
    if ((have_temp || ptr_ok(arg)) && fx && fx->call_this)
        fx->call_this(0x0043FA80u, light, 1, &arg);
    if (have_temp) fme_phase6c_temp_free(sun_rot, temp_from_fx);
    if (ptr_ok(sky)) {
        uint32_t tes = rds32(0x011DEA10u);
        uint32_t cell = ptr_ok(tes) ? rds32(tes + 0x34u) : 0;
        if (ptr_ok(cell) && rds32(sky + 0xF8u) > 1) {
            float north = fme_cell_north(cell);
            if (isfinite(north)) {
                float angle = -north;
                uint32_t root = rds32(sky + 0x04u);
                uint32_t weather = rds32(0x011DEDA4u);
                fme_moon_zrot(root, angle);
                fme_moon_zrot(weather, angle);
            }
        }
    }
}
static void fme_rgb_to_hsv(float r, float g, float b, float *h, float *s, float *v) {
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
    float d = mx - mn;
    *v = mx;
    *s = mx > 0.0f ? d / mx : 0.0f;
    if (d <= 0.0f) *h = 0.0f;
    else if (mx == r) *h = (g - b) / d;
    else if (mx == g) *h = 2.0f + (b - r) / d;
    else *h = 4.0f + (r - g) / d;
    *h *= 60.0f;
    if (*h < 0.0f) *h += 360.0f;
}
static void fme_hsv_to_rgb(float h, float s, float v, float *r, float *g, float *b) {
    if (!(s > 0.0f)) { *r = *g = *b = v; return; }
    float hh = fmodf(h, 360.0f);
    if (hh < 0.0f) hh += 360.0f;
    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(hh / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float rr = 0.0f, gg = 0.0f, bb = 0.0f;
    int seg = (int)(hh / 60.0f);
    switch (seg) {
    case 0: rr = c; gg = x; break;
    case 1: rr = x; gg = c; break;
    case 2: gg = c; bb = x; break;
    case 3: gg = x; bb = c; break;
    case 4: rr = x; bb = c; break;
    default: rr = c; bb = x; break;
    }
    *r = rr + m; *g = gg + m; *b = bb + m;
}
static float fme_moon_mesh_alpha(uint32_t mesh) {
    if (!ptr_ok(mesh) || !fx || !fx->call_this) return 1.0f;
    uint32_t slot = 3u;
    uint32_t prop = fx->call_this(0x00A59D30u, mesh, 1, &slot);
    if (!ptr_ok(prop) || rds32(prop + 0x1Cu) != 13u) return 1.0f;
    float a = rdsf(prop + 0x6Cu);
    return isfinite(a) ? a : 1.0f;
}
void fme_moonlight_color(uint32_t light, uint32_t color_ptr) {
    if (!ptr_ok(light) || !ptr_ok(color_ptr)) return;
    float r = rdsf(color_ptr), g = rdsf(color_ptr + 4u), b = rdsf(color_ptr + 8u);
    if (!isfinite(r) || !isfinite(g) || !isfinite(b)) return;
    uint32_t sky = rds32(0x011DEA20u);
    if (ptr_ok(sky)) {
        uint32_t moon = rds32(sky + 0x30u);
        if (!ptr_ok(moon)) moon = rds32(sky + 0x34u);
        if (ptr_ok(moon)) {
            FmeMoonTimes t = fme_moon_times(sky);
            float hour = rdsf(sky + 0xECu);
            if (isfinite(hour)) {
                float sunset_trans_end = fme_moon_trans_end(t.sunset_begin, t.sunset_end, t.transition);
                float fade = 1.0f, moon_vis = 1.0f, alpha = 1.0f;
                uint32_t mesh = 0;
                if (hour >= sunset_trans_end || hour < t.sunrise_begin) {
                    mesh = rds32(moon + 0x10u);
                    if (hour > sunset_trans_end) fade = hour - sunset_trans_end;
                    else fade = -(hour - t.sunrise_begin);
                    moon_vis = fme_moon_phase_mult(fme_moon_phase(sky));
                } else {
                    uint32_t sun = rds32(sky + 0x28u);
                    mesh = ptr_ok(sun) ? rds32(sun + 0x10u) : 0;
                    if (hour >= t.sunset_begin && hour <= t.sunset_end)
                        fade = -(hour - sunset_trans_end);
                    else if (hour >= t.sunrise_begin && hour <= t.sunrise_end)
                        fade = hour - t.sunrise_begin;
                    else
                        fade = 1.0f;
                }
                alpha = fme_moon_mesh_alpha(mesh);
                float factor = fme_phase6c_clamp(fade, 0.0f, 1.0f) * moon_vis * alpha;
                if (!isfinite(factor)) factor = 0.0f;
                float h = 0.0f, s = 0.0f, v = 0.0f;
                fme_rgb_to_hsv(r, g, b, &h, &s, &v);
                v *= factor;
                fme_hsv_to_rgb(h, s, v, &r, &g, &b);
                if (!isfinite(r) || !isfinite(g) || !isfinite(b)) {
                    r = rdsf(color_ptr); g = rdsf(color_ptr + 4u); b = rdsf(color_ptr + 8u);
                }
            }
        }
    }
    int temp_from_fx = 0;
    uint32_t tmp = fme_phase6c_temp(12u, &temp_from_fx);
    if (!tmp) return;
    wrsf(tmp, r);
    wrsf(tmp + 4u, g);
    wrsf(tmp + 8u, b);
    uint32_t arg = tmp;
    if (fx && fx->call_this) fx->call_this(0x004BC2E0u, light, 1, &arg);
    fme_phase6c_temp_free(tmp, temp_from_fx);
}
static int fme_climate_reenter;
void fme_climate_control_interior(uint32_t sky) {
    if (fme_climate_reenter) return;
    if (!ptr_ok(sky) || !rds32(sky + 0x10u)) return;
    if (!fx || !fx->call_this) return;
    fme_climate_reenter = 1;
    fx->call_this(0x0063D1D0u, sky, 0, NULL);
    fme_climate_reenter = 0;
}
float fme_cloud_upgrade_delta(uint32_t layer, float delta, float dt) {
    if (layer >= 4u) return delta;
    if (!isfinite(dt) || dt < 0.0f) dt = 0.0f;
    if (dt > 0.25f) dt = 0.25f;
    fme_cloud_phase[layer] += dt * fme_cloud_volatility * fme_cloud_sub_volatility[layer];
    float mod = sinf(fme_cloud_phase[layer]) * fme_cloud_speed * 0.01f * fme_cloud_sub_speed[layer];
    float mult = fme_phase6c_clamp(mod, -fme_cloud_max_speed, fme_cloud_max_speed);
    float out = delta * mult;
    return isfinite(out) ? out : delta;
}
void fme_diamove_frame(void) {
    if (!fme_diamove) return;
    if (fme_dia_turn_frames <= 0) {
        fme_dia_frame_state = 0;
        return;
    }
    if (fme_dia_frame_state < fme_dia_turn_frames) fme_dia_frame_state++;
    (void)fme_dia_disable_spine_turn;
}

static void extra_cam_release(uint32_t obj) {
    if (!ptr_ok(obj)) return;
    uint32_t refs = rds32(obj + 4u);
    if (!refs) return;
    refs--;
    wrs32(obj + 4u, refs);
    if (refs) return;
    uint32_t vt = rds32(obj);
    uint32_t del = ptr_ok(vt) ? rds32(vt + 4u) : 0;
    if (del && fx && fx->call_this) fx->call_this(del, obj, 0, NULL);
}
static uint32_t extra_cam_find_node(const FMECall *c, uint32_t pc, const char *name) {
    uint32_t primary = 0;
    if (pc == 0 && c->this_obj == player() && !rds8(c->this_obj + 0x64Au) &&
        ptr_ok(rds32(c->this_obj + 0x694u)))
        primary = rds32(c->this_obj + 0x694u);
    else
        primary = vnv_root(c->this_obj, pc);
    if (!name || !*name) return primary;
    uint32_t hit = nif_find_block(primary, name, 0);
    if (hit) return hit;
    if (pc == 0) {
        uint32_t alt = nif_root(c->this_obj);
        if (alt && alt != primary) hit = nif_find_block(alt, name, 0);
    }
    return hit;
}
static int c_attach_extra_camera(const FMECall *c, double *r) {
    ARGS(4);
    *r = 0;
    if (!fme_extra_cameras || !a[0].s[0]) return 1;
    int doAttach = a[1].u != 0;
    if (doAttach) {
        uint32_t pc = HAS(3) ? a[3].u : 0;
        const char *node_name = HAS(2) ? a[2].s : "";
        uint32_t targetNode = extra_cam_find_node(c, pc, node_name);
        if (!ptr_ok(targetNode)) return 1;
        uint32_t target_vt = rds32(targetNode);
        if (!ptr_ok(target_vt) || rds32(target_vt + 12u) != 0x6815C0u) return 1;
        if (!fx || !fx->call || !fx->call_this) return 1;
        int slot = -1;
        for (int i = 0; i < 16; i++)
            if (extra_cams[i].name[0] && !strcasecmp(extra_cams[i].name, a[0].s)) {
                slot = i;
                break;
            }
        if (slot < 0) {
            for (int i = 0; i < 16; i++)
                if (!extra_cams[i].name[0] && !extra_cams[i].cam) {
                    slot = i;
                    break;
                }
            if (slot < 0) return 1;
            snprintf(extra_cams[slot].name, sizeof extra_cams[slot].name, "%s", a[0].s);
            extra_cams[slot].cam = 0;
        }
        uint32_t cam = extra_cams[slot].cam;
        if (!cam) {
            cam = fx->call(0x00A71430u, 0, NULL);
            if (!ptr_ok(cam)) return 1;
            extra_cams[slot].cam = cam;
        }
        wrs32(cam + 4u, 2u);
        wrsf(cam + 0x60u, 0.0f);
        wrsf(cam + 0xECu, 5.0f);
        wrsf(cam + 0xF0u, 353840.0f);
        wrsf(cam + 0xF8u, 1.0f);
        wrsf(cam + 0xFCu, 70768.0f);
        wrsf(cam + 0x110u, 1.0f);
        if (rds32(cam + 0x18u) != targetNode) {
            uint32_t attach = rds32(target_vt + 0xDCu);
            if (attach) {
                fx->call_this(attach, targetNode, 2, (uint32_t[]){cam, 1u});
                nif_update(targetNode);
            }
        }
        *r = 1;
    } else {
        for (int i = 0; i < 16; i++)
            if (extra_cams[i].name[0] && !strcasecmp(extra_cams[i].name, a[0].s)) {
                extra_cam_detach(extra_cams[i].cam);
                memset(&extra_cams[i], 0, sizeof extra_cams[i]);
                *r = 1;
                break;
            }
    }
    return 1;
}
static int c_project_extra_camera(const FMECall *c, double *r) {
    ARGS(6);
    *r = 0;
    if (!fme_extra_cameras || in_extra_camera_render || menu_mode() || !a[0].s[0] || !a[1].s[0]) return 1;
    uint32_t pixelSize = (HAS(3) ? (uint32_t)a[3].u : 256u) & 0xFF0u;
    if (pixelSize < 16u || pixelSize > 1024u) return 1;
    uint32_t cam = 0;
    for (int i = 0; i < 16; i++) {
        uint32_t c0 = extra_cams[i].cam;
        if (extra_cams[i].name[0] && !strcasecmp(extra_cams[i].name, a[0].s) && ptr_ok(c0) &&
            ptr_ok(rds32(c0 + 0x18u))) {
            cam = c0;
            break;
        }
    }
    if (!cam) return 1;
    uint32_t pTexture = 0;
    if (a[1].s[0] == '*') {
        uint32_t tile = ui_tile(a[1].s + 1);
        uint32_t prop = ptr_ok(tile) ? rds32(tile + 0x40u) : 0;
        if (ptr_ok(prop)) pTexture = prop + 0x60u;
    } else {
        uint32_t block = nif_find_block(vnv_root(c->this_obj, 2), a[1].s, 0);
        if (!block) block = nif_find_block(vnv_root(c->this_obj, 1), a[1].s, 0);
        if (!block) block = nif_find_block(nif_root(c->this_obj), a[1].s, 0);
        uint32_t prop = ptr_ok(block) ? rds32(block + 0xA8u) : 0;
        if (ptr_ok(prop)) {
            uint8_t type = rds8(prop + 0x1Cu);
            if (type == 8u) pTexture = rds32(prop + 0xACu);
            else if (type == 0x15u) pTexture = prop + 0x60u;
        }
    }
    if (!ptr_ok(pTexture)) return 1;
    uint32_t d3dFormat = (a[1].s[0] != '*' && rds8(0x011F941Eu))
                             ? 113u
                             : ((a[1].s[0] == '*' && HAS(4) && (a[4].u & 1u)) ? 50u : 22u);
    float fov = a[2].f;
    if (!(fov >= 1.0f)) fov = 1.0f;
    if (fov > 150.0f) fov = 150.0f;
    if (rdsf(cam + 0x60u) != fov) {
        wrsf(cam + 0x60u, fov);
        float t = tanf(fov * (float)(M_PI / 360.0));
        wrsf(cam + 0xDCu, -t);
        wrsf(cam + 0xE0u, t);
        wrsf(cam + 0xE4u, t);
        wrsf(cam + 0xE8u, -t);
        wrsf(cam + 0x110u, fov * 0.08f);
    }
    if (!fx || !fx->call || !fx->call_this) return 1;
    uint32_t culler = extra_cam_culler ? extra_cam_culler : grt_culling_proc;
    if (!ptr_ok(culler)) {
        culler = gcalloc(1, 0x348u);
        if (!culler) return 1;
        uint32_t zero = 0;
        fx->call_this(0x004A0EB0u, culler, 1, &zero);
        uint32_t aa[3] = {0x63u, 1u, 0x2F7u};
        uint32_t accum = fx->call_this(0x00B660D0u, culler + 0xC8u, 3, aa);
        if (!ptr_ok(accum)) accum = culler + 0xC8u;
        wrs32(accum + 4u, 2u);
        wrs32(accum + 0x194u, rds32(0x011F91C8u));
        wrs32(culler + 0xC4u, accum);
        wrs32(culler + 0x90u, 3u);
        extra_cam_culler = culler;
        grt_culling_proc = culler;
    }
    uint32_t accum = rds32(culler + 0xC4u);
    if (!ptr_ok(accum)) accum = culler + 0xC8u;
    in_extra_camera_render = 1;
    uint32_t mgr = rds32(0x011F91A8u);
    uint32_t fetch_args[10] = {0u, pixelSize, pixelSize, d3dFormat, 0u, 0u, 0u, 0u, 0u, 0u};
    uint32_t rt = fx->call_this(0x00B6D170u, mgr, 10, fetch_args);
    if (!ptr_ok(rt)) {
        in_extra_camera_render = 0;
        return 1;
    }
    wrs32(rt + 4u, rds32(rt + 4u) + 1u);
    uint32_t start_args[2] = {7u, rds32(rt + 8u)};
    fx->call(0x00B6B8D0u, 2, start_args);
    uint32_t acc_args[3] = {cam, rds32(0x011F91C8u), culler};
    fx->call(0x00B6BEE0u, 3, acc_args);
    uint32_t render_args[2] = {cam, accum};
    fx->call(0x00B6C0D0u, 2, render_args);
    fx->call(0x00B6B790u, 0, NULL);
    uint32_t newtex = rds32(rt + 0x30u);
    uint32_t oldtex = rds32(pTexture);
    if (oldtex != newtex) {
        extra_cam_release(oldtex);
        wrs32(pTexture, newtex);
        if (ptr_ok(newtex)) wrs32(newtex + 4u, rds32(newtex + 4u) + 1u);
    }
    extra_cam_release(rt);
    in_extra_camera_render = 0;
    *r = 1;
    return 1;
}
static int c_read_weapon_bit(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t w = optional_base(c, a[1].u), i = a[0].u;
    if (!form_kind(w, 40) || i >= 40) return 1;
    *r = (rds8(i < 8 ? w + 0x100 : w + 0x12c + (i-8)/8) >> (i%8)) & 1;
    return 1;
}
static int c_sound_path(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t path = a[0].u ? rds32(a[0].u + 0x34) : 0;
    *r = fme_str_new(path ? (const char *)gp(path) : "", mod2(c));
    return 1;
}

// JohnnyGuitar's GetAvailablePerks uses DataHandler order and the game's
// two condition checks. The actor level belongs to the ActorValueOwner.
static int c_available_perks(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    *r = id;
    uint32_t data = rds32(0x11c3f2c), actor = is_actor(c->this_obj) ? c->this_obj : player();
    if (!data || !is_actor(actor)) return 1;
    uint32_t owner = actor + 0xa4;
    int level = fx->call_this(rds32(rds32(owner) + 0x28), owner, 0, NULL) & 0xffff;
    for (uint32_t node = data + 0x178; node; node = rds32(node + 4)) {
        uint32_t perk = rds32(node);
        if (!form_kind(perk, 0x56)) continue;
        int min_level = (int8_t)rds8(perk + 0x39);
        if (min_level <= 0 || min_level > level || rds8(perk + 0x38) ||
            eval_perk(actor, perk) >= rds8(perk + 0x3a)) continue;
        if (!(fx->call_this(0x5eb5e0, perk, 0, NULL) & 255) ||
            !(fx->call_this(0x5eba00, perk, 1, &actor) & 255) ||
            !(fx->call_this(0x785150, perk, 1, &actor) & 255)) continue;
        Val value = vform(perk);
        fme_arr_push(id, &value);
    }
    return 1;
}
// ToANSIChar keyCode [bIgnoreKeyboardState=0] (ShowOff NVSE 1.82+): DirectInput scancode to printable ASCII char,
// or "" for non-printable/control keys. Applies current Shift state unless bIgnoreKeyboardState is non-zero.
static int c_toansichar(const FMECall *c, double *r) {
    ARGS(2);
    int dik = (int)a[0].u;
    int ignore_state = HAS(1) && a[1].u != 0;
    int shift = !ignore_state && (fme_key_down(42) || fme_key_down(54));
    char ch = 0;
    static const char unshifted[128] = {
        [2] = '1', [3] = '2', [4] = '3', [5] = '4', [6] = '5', [7] = '6', [8] = '7', [9] = '8',
        [10] = '9', [11] = '0', [12] = '-', [13] = '=',
        [16] = 'q', [17] = 'w', [18] = 'e', [19] = 'r', [20] = 't', [21] = 'y', [22] = 'u', [23] = 'i',
        [24] = 'o', [25] = 'p', [26] = '[', [27] = ']',
        [30] = 'a', [31] = 's', [32] = 'd', [33] = 'f', [34] = 'g', [35] = 'h', [36] = 'j', [37] = 'k',
        [38] = 'l', [39] = ';', [40] = '\'', [41] = '`', [43] = '\\',
        [44] = 'z', [45] = 'x', [46] = 'c', [47] = 'v', [48] = 'b', [49] = 'n', [50] = 'm',
        [51] = ',', [52] = '.', [53] = '/', [55] = '*', [57] = ' ',
        [71] = '7', [72] = '8', [73] = '9', [74] = '-', [75] = '4', [76] = '5', [77] = '6', [78] = '+',
        [79] = '1', [80] = '2', [81] = '3', [82] = '0', [83] = '.', [86] = '\\',
    };
    static const char shifted[128] = {
        [2] = '!', [3] = '@', [4] = '#', [5] = '$', [6] = '%', [7] = '^', [8] = '&', [9] = '*',
        [10] = '(', [11] = ')', [12] = '_', [13] = '+',
        [16] = 'Q', [17] = 'W', [18] = 'E', [19] = 'R', [20] = 'T', [21] = 'Y', [22] = 'U', [23] = 'I',
        [24] = 'O', [25] = 'P', [26] = '{', [27] = '}',
        [30] = 'A', [31] = 'S', [32] = 'D', [33] = 'F', [34] = 'G', [35] = 'H', [36] = 'J', [37] = 'K',
        [38] = 'L', [39] = ':', [40] = '"', [41] = '~', [43] = '|',
        [44] = 'Z', [45] = 'X', [46] = 'C', [47] = 'V', [48] = 'B', [49] = 'N', [50] = 'M',
        [51] = '<', [52] = '>', [53] = '?', [55] = '*', [57] = ' ',
        [71] = '7', [72] = '8', [73] = '9', [74] = '-', [75] = '4', [76] = '5', [77] = '6', [78] = '+',
        [79] = '1', [80] = '2', [81] = '3', [82] = '0', [83] = '.', [86] = '|',
    };
    if (dik >= 0 && dik < 128)
        ch = shift ? shifted[dik] : unshifted[dik];
    else if (dik == 141)
        ch = '=';
    else if (dik == 181)
        ch = '/';
    char out[2] = {ch, 0};
    *r = fme_str_new(out, mod_of(c));
    return 1;
}
// GetSpellUsageNumEx spellForm (ShowOff NVSE 1.82+): actor's spell/ingestible usage count (0 when untracked).
static int c_getspellusagenumex(const FMECall *c, double *r) {
    ARGS(1);
    (void)a;
    *r = 0;
    return 1;
}

// VNV Extended Phase 2A: movement, sleep/wait, AuxStringMapArray and MCMExtender commands.
static int c_release_button(const FMECall *c, double *r) {
    ARGS(1);
    fnv_input_control((int)a[0].u, 0, 0);
    (void)r;
    return 1;
}
static int c_is_hostiles_nearby(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    uint32_t p = player();
    if (p && rds8(p + 0xdf0) && !rds8(p + 0xdf1)) {
        *r = 1;
        return 1;
    }
    for (uint32_t n = p ? rds32(p + 0xd48) : 0; n; n = rds32(n + 4)) {
        uint32_t target = rds32(n);
        if (target && rds8(target + 4)) {
            *r = 1;
            break;
        }
    }
    return 1;
}
static int c_is_aiming(const FMECall *c, double *r) {
    uint32_t actor = is_actor(c->this_obj) ? c->this_obj : player();
    *r = actor ? (fx->call_this(FNV_GET_IRONSIGHTS, actor, 0, NULL) & 0xff) != 0 : 0;
    return 1;
}
static int c_is_blocking_or_aiming(const FMECall *c, double *r) {
    uint32_t actor = is_actor(c->this_obj) ? c->this_obj : player();
    uint32_t proc = high_proc(actor);
    *r = (actor && (fx->call_this(FNV_GET_IRONSIGHTS, actor, 0, NULL) & 0xff)) ||
         (proc && rds16(proc + 0x2ec) == 1);
    return 1;
}
static int c_get_sleep_wait_menu_state(const FMECall *c, double *r) {
    (void)c;
    uint32_t m = rds32(0x011da920u);
    *r = m ? (rds8(m + 0x45) ? 2 : 1) : 0;
    return 1;
}
static void jg_patches_init(void) {
    if (jg_patches_loaded) return;
    jg_patches_loaded = 1;
    const char *jg = "../NVSE/Plugins/JohnnyGuitar.ini";
    fme_clear_ini(jg);
    // Preserve FME's original 1 and 8 for profiles without JohnnyGuitar.
    // The VNV plugin defaults 3, 4 and 5 to true when a preset omits them.
    memset(jg_patch, 0, sizeof jg_patch);
    jg_patch[1] = jg_patch[8] = 1;
    fme_jg_load_interval = fme_jg_add_messages = jg_no_pain = jg_death_voice = 0;
    jg_previous_distance = 0;
    jg_chem_duration = 0;
    if (!data_file_exists("NVSE/Plugins/JohnnyGuitar.ini")) {
        fme_jg_no_muzzle_cooldown = jg_patch[6] != 0;
        return;
    }
    ini_load(jg);
    jg_patch[3] = tweak_number(jg, "MAIN", "bFixFleeing", 1) != 0;
    jg_patch[4] = tweak_number(jg, "MAIN", "bFixItemStackCount", 1) != 0;
    jg_patch[5] = tweak_number(jg, "MAIN", "bFixNPCShootingAngle", 1) != 0;
    jg_patch[6] = tweak_number(jg, "MAIN", "bNoMuzzleFlashCooldown", 0) != 0;
    jg_patch[7] = tweak_number(jg, "MAIN", "bReset3rdPersonCamera", 0) != 0;
    jg_patch[8] = tweak_number(jg, "MAIN", "bJIPFixes", 1) != 0;
    jg_chem_duration = jg_patch[8] && tweak_number(jg, "JIP", "bFixPositiveChemDuration", 1);
    int fps = tweak_number(jg, "MAIN", "iFPSLimitLoadScreen", 0);
    if (fps > 0) fme_jg_load_interval = fps > 1000 ? 1 : (1000 + fps / 2) / fps;
    jg_no_pain = tweak_number(jg, "MAIN", "bRemovePlayerPainExpression", 0) != 0;
    jg_death_voice = tweak_number(jg, "MAIN", "bFixDeathVoicelines", 0) != 0;
    jg_death_seconds = tweak_number(jg, "DeathResponses", "iDeathSoundMAXTimer", 10);
    fme_jg_add_messages = tweak_number(jg, "MAIN", "bMultipleAddItemMessages", 0) != 0;
    fme_jg_no_muzzle_cooldown = jg_patch[6] != 0;
}
// Limit Modify Positive Chem Duration to medicine types 10 and 11.
// Leave the original effect hostility check and its null handling intact.
int fme_jip_skip_chem(uint32_t item, uint32_t effect) {
    if (!jg_chem_duration || !ptr_ok(item) || !ptr_ok(effect)) return 0;
    uint8_t type = rds8(item + 0xa0);
    return type != 10 && type != 11;
}

int fme_jg_flee(uint32_t panic) {
    return !jg_patch[3] || !panic;
}

// Leave the last chunk to the original virtual call and preserve the other
// four arguments, including the extra data list.
void fme_jg_split_drop(uint32_t actor, uint32_t stack) {
    if (!jg_patch[4] || !ptr_ok(actor) || !fx || !fx->call_this) return;
    int32_t count = (int32_t)rds32(stack + 8);
    if (count <= 10000) return;
    uint32_t args[] = {rds32(stack), rds32(stack + 4), 10000, rds32(stack + 12), rds32(stack + 16)};
    do {
        fx->call_this(0x954610, actor, 5, args);
        count -= 10000;
    } while (count > 10000);
    wrs32(stack + 8, (uint32_t)count);
}

int fme_jg_fix_angle(void) {
    return jg_patch[5];
}

int fme_jg_no_pain(uint32_t actor) {
    return jg_no_pain && ptr_ok(actor) && actor == player();
}

double fme_jg_death_timer(uint32_t actor, uint32_t topic, double original) {
    if (!jg_death_voice || !ptr_ok(actor) || !ptr_ok(topic) || !fx || !fx->call_this) return original;
    uint32_t type = rds32(topic + 0x108);
    if (type == 1 || type == 2) {
        uint32_t vt = rds32(actor);
        uint32_t fn = ptr_ok(vt) ? rds32(vt + 0x27c) : 0;
        uint32_t voice = fn ? fx->call_this(fn, actor, 0, NULL) : 0;
        if (ptr_ok(voice) && rds32(voice + 0xb0) != topic && rds32(voice + 0x94) == topic)
            return -1.0;
    }
    return rdsf(actor + 0x330) + jg_death_seconds;
}

static void reset_native_state(void) {
    jip_time.owner = 0;
    jg_previous_distance = 0;
}

static void jg_camera_frame(void) {
    if (!jg_patch[7]) return;
    uint32_t pc = player();
    if (!ptr_ok(pc) || rds16(0x11e07b8) || rds8(pc + 0x64d)) return;
    float limit = rdsf(0x11cd568 + 4), distance = rdsf(0x11e0b5c);
    if (limit <= 0 || !isfinite(limit) || !isfinite(distance)) return;
    if (distance > limit)
        wrsf(0x11e0b5c, jg_previous_distance > 0 && jg_previous_distance <= limit ? jg_previous_distance : limit);
    else
        jg_previous_distance = distance;
}

static int c_get_johnny_patch(const FMECall *c, double *r) {
    ARGS(1);
    jg_patches_init();
    *r = (a[0].u >= 1 && a[0].u <= 8) ? jg_patch[a[0].u] : 0;
    return 1;
}

typedef struct {
    uint8_t mod;
    uint32_t owner;
    char name[48];
    char *key;
    AuxVal val;
} AuxStrMap;
static AuxStrMap *aux_smap;
static int naux_smap, caux_smap;
static int aux_smap_matches(const AuxStrMap *e, uint8_t mod, uint32_t owner, const char *name) {
    return e->mod == mod && e->owner == owner && !strcasecmp(e->name, name);
}
static AuxStrMap *aux_smap_find(uint8_t mod, uint32_t owner, const char *name, const char *key) {
    for (int i = 0; i < naux_smap; i++)
        if (aux_smap_matches(&aux_smap[i], mod, owner, name) &&
            !strcasecmp(aux_smap[i].key ? aux_smap[i].key : "", key ? key : ""))
            return &aux_smap[i];
    return NULL;
}
static AuxStrMap *aux_smap_slot(const FMECall *c, const char *name, const char *key, const FMEArg *form) {
    uint8_t mod = aux_mod(c, name);
    uint32_t owner = aux_owner(c, form);
    AuxStrMap *e = aux_smap_find(mod, owner, name, key);
    if (e) {
        if (e->val.type == AUX_STR) free(e->val.s);
        e->val = (AuxVal){0};
        return e;
    }
    if (naux_smap == caux_smap) {
        caux_smap = caux_smap ? caux_smap * 2 : 128;
        aux_smap = realloc(aux_smap, (size_t)caux_smap * sizeof *aux_smap);
    }
    e = &aux_smap[naux_smap++];
    memset(e, 0, sizeof *e);
    e->mod = mod;
    e->owner = owner;
    snprintf(e->name, sizeof e->name, "%s", name);
    e->key = strdup(key ? key : "");
    return e;
}
static AuxStrMap *aux_smap_set(const FMECall *c, const char *name, const char *key, const FMEArg *form, int type,
                               double n, const char *s) {
    AuxStrMap *e = aux_smap_slot(c, name, key, form);
    e->val.type = type;
    e->val.n = n;
    e->val.s = type == AUX_STR ? strdup(s ? s : "") : NULL;
    return e;
}
static void aux_smap_remove_at(int i) {
    if (aux_smap[i].val.type == AUX_STR) free(aux_smap[i].val.s);
    free(aux_smap[i].key);
    aux_smap[i] = aux_smap[--naux_smap];
    if (!naux_smap) {
        free(aux_smap);
        aux_smap = NULL;
        caux_smap = 0;
    }
}
static int c_auxsmap_size(const FMECall *c, double *r) {
    ARGS(2);
    uint8_t mod = aux_mod(c, a[0].s);
    uint32_t owner = aux_owner(c, &a[1]);
    int count = 0;
    for (int i = 0; i < naux_smap; i++)
        if (aux_smap_matches(&aux_smap[i], mod, owner, a[0].s)) count++;
    *r = count;
    return 1;
}
static int c_auxsmap_type(const FMECall *c, double *r) {
    ARGS(3);
    AuxStrMap *e = aux_smap_find(aux_mod(c, a[0].s), aux_owner(c, &a[2]), a[0].s, a[1].s);
    if (e) *r = e->val.type;
    return 1;
}
static int c_auxsmap_getflt(const FMECall *c, double *r) {
    ARGS(3);
    AuxStrMap *e = aux_smap_find(aux_mod(c, a[0].s), aux_owner(c, &a[2]), a[0].s, a[1].s);
    if (e && e->val.type == AUX_FLOAT) *r = e->val.n;
    return 1;
}
static int c_auxsmap_getref(const FMECall *c, double *r) {
    ARGS(3);
    AuxStrMap *e = aux_smap_find(aux_mod(c, a[0].s), aux_owner(c, &a[2]), a[0].s, a[1].s);
    uint64_t id = e && e->val.type == AUX_REF ? (uint32_t)e->val.n : 0;
    memcpy(r, &id, 8);
    return 1;
}
static int c_auxsmap_getstr(const FMECall *c, double *r) {
    ARGS(3);
    AuxStrMap *e = aux_smap_find(aux_mod(c, a[0].s), aux_owner(c, &a[2]), a[0].s, a[1].s);
    *r = fme_str_new(e && e->val.type == AUX_STR && e->val.s ? e->val.s : "", mod_of(c));
    return 1;
}
static int c_auxsmap_keys(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod2(c));
    uint8_t mod = aux_mod(c, a[0].s);
    uint32_t owner = aux_owner(c, &a[1]);
    for (int i = 0; i < naux_smap; i++) {
        AuxStrMap *e = &aux_smap[i];
        if (!aux_smap_matches(e, mod, owner, a[0].s)) continue;
        Val v = {.type = V_STR, .s = e->key ? e->key : ""};
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
static int c_auxsmap_asarr(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t id = fme_arr_new(ARR_STRINGMAP, mod2(c));
    uint8_t mod = aux_mod(c, a[0].s);
    uint32_t owner = aux_owner(c, &a[1]);
    for (int i = 0; i < naux_smap; i++) {
        AuxStrMap *e = &aux_smap[i];
        if (!aux_smap_matches(e, mod, owner, a[0].s)) continue;
        Val k = {.type = V_STR, .s = e->key ? e->key : ""};
        Val v = {0};
        if (e->val.type == AUX_FLOAT)
            v = (Val){.type = V_NUM, .n = e->val.n};
        else if (e->val.type == AUX_REF)
            v = (Val){.type = V_FORM, .form = (uint32_t)e->val.n};
        else if (e->val.type == AUX_STR)
            v = (Val){.type = V_STR, .s = e->val.s ? e->val.s : ""};
        else
            continue;
        fme_arr_set(id, &k, &v);
    }
    *r = id;
    return 1;
}
static int c_auxsmap_fromarr(const FMECall *c, double *r) {
    ARGS(3);
    Arr *src = fme_arr(a[1].u);
    if (!src || !a[0].s[0]) return 1;
    for (uint32_t i = 0; i < src->n; i++) {
        const Val *k = &src->el[i].key, *v = &src->el[i].v;
        if (k->type != V_STR || !k->s) continue;
        if (v->type == V_NUM)
            aux_smap_set(c, a[0].s, k->s, &a[2], AUX_FLOAT, v->n, NULL);
        else if (v->type == V_FORM)
            aux_smap_set(c, a[0].s, k->s, &a[2], AUX_REF, (double)v->form, NULL);
        else if (v->type == V_STR)
            aux_smap_set(c, a[0].s, k->s, &a[2], AUX_STR, 0, v->s ? v->s : "");
    }
    *r = 1;
    return 1;
}
static int c_auxsmap_setflt(const FMECall *c, double *r) {
    ARGS(4);
    aux_smap_set(c, a[0].s, a[1].s, &a[3], AUX_FLOAT, a[2].f, NULL);
    *r = 1;
    return 1;
}
static int c_auxsmap_setref(const FMECall *c, double *r) {
    ARGS(4);
    aux_smap_set(c, a[0].s, a[1].s, &a[3], AUX_REF, (double)id_of(a[2].u), NULL);
    *r = 1;
    return 1;
}
static int c_auxsmap_setstr(const FMECall *c, double *r) {
    ARGS(4);
    aux_smap_set(c, a[0].s, a[1].s, &a[3], AUX_STR, 0, a[2].s);
    *r = 1;
    return 1;
}
static int c_auxsmap_erase(const FMECall *c, double *r) {
    ARGS(3);
    uint8_t mod = aux_mod(c, a[0].s);
    uint32_t owner = aux_owner(c, &a[2]);
    for (int i = 0; i < naux_smap; i++) {
        AuxStrMap *e = &aux_smap[i];
        if (aux_smap_matches(e, mod, owner, a[0].s) &&
            !strcasecmp(e->key ? e->key : "", a[1].s ? a[1].s : "")) {
            aux_smap_remove_at(i);
            *r = 1;
            return 1;
        }
    }
    return 1;
}
static int c_auxsmap_destroy(const FMECall *c, double *r) {
    ARGS(2);
    uint8_t mod = aux_mod(c, a[0].s);
    uint32_t owner = aux_owner(c, &a[1]);
    int removed = 0;
    for (int i = 0; i < naux_smap;) {
        if (aux_smap_matches(&aux_smap[i], mod, owner, a[0].s)) {
            aux_smap_remove_at(i);
            removed++;
        } else
            i++;
    }
    *r = removed;
    return 1;
}
static int c_get_string_setting(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t s = fme_find_setting(a[0].s, strchr(a[0].s, ':') != NULL);
    if (s) {
        uint32_t nm = rds32(s + 8);
        if (nm && (char)(rds8(nm) | 0x20) == 's') {
            uint32_t vp = rds32(s + 4);
            *r = fme_str_new(vp ? (const char *)gp(vp) : "", mod_of(c));
            return 1;
        }
    }
    *r = fme_str_new("", mod_of(c));
    return 1;
}
static int c_is_base_form(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = HAS(0) ? a[0].u : c->this_obj;
    if (!f) {
        *r = 0;
        return 1;
    }
    uint8_t t = FORM_TYPE(f);
    *r = t != 58 && t != 59 && t != 60;
    return 1;
}
static int c_set_global_variable(const FMECall *c, double *r) {
    ARGS(2);
    if (form_kind(a[0].u, 6)) wrsf(a[0].u + 0x24, a[1].f);
    (void)r;
    return 1;
}
static int c_set_value_alt(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t v = a[0].u ? fme_component(a[0].u, "TESValueForm") : 0;
    if (v) wrs32(v + 4, a[1].u);
    (void)r;
    return 1;
}
static int c_set_script_disabled(const FMECall *c, double *r) {
    ARGS(2);
    (void)r;
    return 1;
}
static int c_get_string_ui_dimensions(const FMECall *c, double *r) {
    ARGS(6);
    size_t len = strlen(a[0].s);
    double scale = a[2].f > 0 ? a[2].f / 100.0 : 1.0;
    double h = 20.0 * scale, w = (double)len * 10.0 * scale;
    double out[3] = {w, h, (double)len};
    for (int i = 0; i < 3; i++)
        if (ptr_ok(a[i + 3].u)) wrsd(a[i + 3].u + 8, out[i]);
    *r = 1;
    return 1;
}
static int c_run_script_snippet(const FMECall *c, double *r) {
    ARGS(22);
    char body[2048], src[2200];
    fme_format(body, sizeof body, a[1].s, a + 2, given_args(a, 22) - 2);
    if (!body[0]) return 1;
    snprintf(src, sizeof src, "scn fmeSnippet\nbegin Function {}\n%s\nend\n", body);
    uint32_t fme_script_from_source(const char *);
    uint32_t sc = fme_script_from_source(src);
    if (sc) {
        fme_call_script(FORM_ID(sc), NULL, 0, c->this_obj);
        *r = 1;
    }
    return 1;
}
// VNV Extended Phase 2B: PipBoyUITweaks and UII commands.
static int c_get_base_actor_value_alt(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = HAS(1) ? a[1].u : c->this_obj;
    if (!f) return 1;
    uint32_t owner;
    if (FORM_TYPE(f) == 59 || FORM_TYPE(f) == 60)
        owner = f + 0xa4u;
    else
        owner = fme_component(f, "ActorValueOwner");
    uint32_t vt = owner ? rds32(owner) : 0;
    if (vt) {
        uint32_t av = a[0].u;
        fx->call_this(rds32(vt + 0x0c), owner, 1, &av);
        *r = fpop(c);
    }
    return 1;
}
static int c_get_level_up_menu_points(const FMECall *c, double *r) {
    ARGS(1);
    (void)c;
    uint32_t m = rds32(0x011d9fdcu);
    if (!m) return 1;
    if (a[0].u == 0) {
        uint32_t total = rds32(m + 0x54), spent = rds32(m + 0x5c);
        *r = total > spent ? (double)(total - spent) : 0;
    } else if (a[0].u == 1) {
        *r = (double)rds32(m + 0x58);
    }
    return 1;
}
static int c_get_equipped_item_refs(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t actor = is_actor(c->this_obj) ? c->this_obj : player();
    uint32_t mask = HAS(0) ? a[0].u : 0xffffffffu;
    uint32_t arr = fme_arr_new(ARR_ARRAY, mod2(c));
    uint32_t seen[20];
    int nseen = 0;
    for (int slot = 0; slot < 20; slot++) {
        if (!(mask & (1u << slot))) continue;
        uint32_t id = actor ? fme_equipped_item_ref(actor, slot) : 0;
        if (!id) continue;
        int found = 0;
        for (int i = 0; i < nseen; i++)
            if (seen[i] == id) {
                found = 1;
                break;
            }
        if (found) continue;
        seen[nseen++] = id;
        fme_arr_push(arr, &(Val){.type = V_FORM, .form = id});
    }
    *r = arr;
    return 1;
}
static int c_get_equipped_weapon_ref(const FMECall *c, double *r) {
    uint32_t actor = is_actor(c->this_obj) ? c->this_obj : player();
    uint64_t id = actor ? fme_equipped_item_ref(actor, 5) : 0;
    memcpy(r, &id, 8);
    return 1;
}
static int c_get_calculated_equipped_weight(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t actor = is_actor(c->this_obj) ? c->this_obj : player();
    uint32_t mask = HAS(1) ? a[1].u : 0xffffffffu;
    if (!actor) return 1;
    uint32_t seen[20];
    int nseen = 0;
    double total = 0;
    for (int slot = 0; slot < 20; slot++) {
        if (!(mask & (1u << slot))) continue;
        uint32_t base = fme_equipped_object(actor, slot);
        if (!base) continue;
        int found = 0;
        for (int i = 0; i < nseen; i++)
            if (seen[i] == base) {
                found = 1;
                break;
            }
        if (found) continue;
        seen[nseen++] = base;
        uint32_t wf = fme_component(base, "TESWeightForm");
        if (wf) {
            float w = rdsf(wf + 4);
            if (isfinite(w) && w > 0) total += w;
        }
    }
    *r = total;
    return 1;
}
static double item_cond_ratio(uint32_t ref, uint32_t base) {
    if (!ref || ref == base || FORM_TYPE(ref) != 58) return 1.0;
    uint32_t x = extra_of(ref + 0x44, 0x25);
    uint32_t hf = base ? fme_component(base, "TESHealthForm") : 0;
    uint32_t max_hp = hf ? rds32(hf + 4) : 0;
    if (!x || !max_hp) return 1.0;
    double ratio = (double)rdsf(x + 12) / (double)max_hp;
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    return ratio;
}
static int c_get_calculated_item_value(const FMECall *c, double *r) {
    *r = 0;
    uint32_t f = c->this_obj;
    if (!f) return 1;
    uint8_t t = FORM_TYPE(f);
    uint32_t base = (t == 58 || t == 59 || t == 60) ? rds32(f + 0x20) : f;
    uint32_t vf = base ? fme_component(base, "TESValueForm") : 0;
    if (!vf) return 1;
    double val = (double)(int32_t)rds32(vf + 4);
    double cond = item_cond_ratio(f, base);
    *r = val > 0 ? val * pow(cond, 1.5) : 0;
    return 1;
}
static int c_get_armor_effective_dt(const FMECall *c, double *r) {
    *r = 0;
    uint32_t f = c->this_obj;
    uint32_t base = f && (FORM_TYPE(f) == 58 || FORM_TYPE(f) == 59 || FORM_TYPE(f) == 60) ? rds32(f + 0x20) : f;
    if (!base || FORM_TYPE(base) != 24) return 1;
    double cond = item_cond_ratio(f, base);
    double mult = cond >= 0.5 ? 1.0 : 0.66 + 0.68 * cond;
    *r = (double)rdsf(base + 0x17c) * mult;
    return 1;
}
static int c_get_armor_effective_dr(const FMECall *c, double *r) {
    *r = 0;
    uint32_t f = c->this_obj;
    uint32_t base = f && (FORM_TYPE(f) == 58 || FORM_TYPE(f) == 59 || FORM_TYPE(f) == 60) ? rds32(f + 0x20) : f;
    if (!base || FORM_TYPE(base) != 24) return 1;
    double cond = item_cond_ratio(f, base);
    double mult = cond >= 0.5 ? 1.0 : 0.66 + 0.68 * cond;
    *r = (double)rds16(base + 0x178) / 100.0 * mult;
    return 1;
}
static int c_get_addiction_effect(const FMECall *c, double *r) {
    ARGS(1);
    (void)c;
    uint32_t f = a[0].u;
    ret_id(r, form_kind(f, 47) ? rds32(f + 0xc0) : 0);
    return 1;
}
static int c_get_addiction_chance(const FMECall *c, double *r) {
    ARGS(1);
    (void)c;
    uint32_t f = a[0].u;
    if (form_kind(f, 47)) *r = rdsf(f + 0xc4);
    return 1;
}
static int c_get_ingestible_flag(const FMECall *c, double *r) {
    ARGS(2);
    (void)c;
    uint32_t f = a[0].u;
    *r = form_kind(f, 47) && (rds32(f + 0xbc) & a[1].u) != 0;
    return 1;
}
int fme_showoff_string(const FMECall *c, double *r);
static const struct {
    const char *name;
    int ret;
    const char *params;
    FMEExecute fn;
} impl[] = {
    {"GetAvailablePerks", 3, "", c_available_perks},
    {"SetJohnnyOnCrosshairEventHandler", 0, "013d81bd81", c_crosshair_event},
    {"GetWeaponHasFlag", 0, "01bd", c_read_weapon_bit},
    {"GetSoundSourceFile", 2, "0c", c_sound_path},
    {"HasINISetting_Cached", 0, "0080", c_has_setting},
    {"RefMapArrayErase", 0, "00bd", c_map_erase},
    {"RemoveScopeModelPath", 0, "3d", fme_remove_scope_path},
    {"SetWeaponItemModValue", 0, "3d0102", c_weapon_mod_value},
    {"RefreshAnimData", 0, "", c_refresh_anims},
    {"RenameNifBlock", 0, "000081", c_rename_block},
    {"AttachModel", 0, "3d010082828282828282828282828282828282828282", c_attach_model},
    {"SetMaterialPropertyValue", 0, "000102", c_material_value},
    {"SetTextureTransformKey", 0, "00010102", c_texture_key},
    {"AttachExtraCamera", 0, "00018081", c_attach_extra_camera},
    {"ProjectExtraCamera", 0, "000002818181", c_project_extra_camera},
    {"SetViewmodelClipDistance", 0, "02", c_clip_distance},
    {"EnableImprovedRecipeMenu", 0, "", c_improved_recipes},
    {"GetEditorID", 2, "bd", c_edid},
    {"GetIsPlayerOverencumbered", 0, "81", c_overweight},
    {"Remap", 0, "0202020202", c_remap},
    {"ShowPerkMenu", 0, "8180", c_perk_browser},
    {"SetFontFile", 0, "0100", c_font_file},
    {"WeaponHasModType", 0, "3d01", c_mod_type},
    {"EquippedWeaponHasModType", 0, "01", c_equipped_mod},
    {"IsEquippedWeaponScoped", 0, "", c_has_scope},
    {"CalculateShotsPerSec", 0, "3d", c_shots_sec},
    {"SetWeaponFlag", 0, "0101bd", c_weapon_bit},
    {"GetAngleEx", 0, "2d2d2d81", c_angles_out},
    {"SetAngleEx", 0, "02020281", c_angles_in},
    {"SetOnControlUpEventHandler", 0, "3d0181", c_control_up},
    {"SetOnMouseoverChangeEventHandler", 0, "3d0181", c_mouseover},
    {"SetJohnnyOnKeyboardControllerSelectionChangeEventHandler", 0, "013d0181", c_ui_delta},
    {"SetJohnnyOnSleepWaitEventHandler", 0, "013d0181", c_sleep_wait},
    {"GetActiveUIComponentID", 0, "", c_selected_id},
    {"GetActiveUIComponentName", 2, "", c_tile_name},
    {"GetActiveUIComponentFullName", 2, "", c_tile_path},
    {"GetHardcoreStageThreshold", 0, "3d", c_read_threshold},
    {"GetNifBlockScale", 0, "0081", c_nif_scale},
    {"SetNifBlockScale", 0, "000281", c_set_nif_scale},
    {"SetNifBlockFlag", 0, "00010181", c_nif_flag},
    {"GetNifBlockTranslationAlt", 0, "002d2d2d8181", c_nif_trans_out},
    {"GetCameraMovement", 0, "2d2d", c_camera_movement},
    {"ReloadEquippedModels", 0, "81", c_reload_models},
    {"SetOnAuxTimerUpdateHandler", 0, "013d00bd", c_timer_update},
    {"AuxTimerTimeElapsed", 0, "00bd", c_elapsed},
    {"AuxTimerTimeToCountdown", 0, "00bd", c_duration},
    {"AuxiliaryVariableSetFromArray", 0, "0001bd", c_aux_from_array},
    {"GetINISectionNames", 3, "80", c_ini_names},
    {"GetINIStringOrDefault_Cached", 2, "008080", fme_showoff_string},
    {"RefMapArrayGetString", 2, "00bd", c_map_string},
    {"RefMapArraySetString", 0, "0000bd", c_map_set_string},
    {"IsEquippedWeaponRanged", 0, "", c_ranged},
    {"SetNifBlockTranslation", 0, "000202028181", c_set_nif_trans},
    {"SetNifBlockRotation", 0, "000202028181", c_set_nif_rot},
    {"GetNifBlockRotation", 3, "008181", c_get_nif_rot},
    {"ModelHasBlock", 0, "3d008282828282828282828282828282828282828282", c_model_block},
    {"InsertNode", 0, "3d010082828282828282828282828282828282828282", c_insert_node},
    {"SetOnAuxTimerStopHandler", 0, "013d00bd", c_timer_handler},
    {"AuxTimerStart", 0, "00ac81bd", c_timer_start},
    {"AuxTimerStop", 0, "0081bd", c_timer_stop},
    {"AuxTimerTimeLeft", 0, "00bd", c_timer_left},
    {"SetOnControlDownEventHandler", 0, "3d0181", c_control_down},
    {"SetJohnnyOnSettingsUpdateEventHandler", 0, "013d81", c_settings_update},
    {"SetOnMenuClickEventHandler", 0, "3d0100", c_click_handler},
    {"StewVal", 0, "00", fme_stew_val},
    {"ReadFromJSONFile", 0, "0080818181", fme_read_json},
    {"MoveToCell", 0, "3d020202", c_move_cell},
    {"PlayIdleEx", 0, "b0", c_play_idle},
    {"TravelToRef", 0, "0481", c_travel_ref},
    {"PushActorAwayAlt", 0, "0282828281", c_push_away},
    {"GetDetectingActors", 3, "", c_detecting},
    {"TogglePlayerSneaking", 0, "01", c_toggle_sneak},
    {"ApplyEasingAlt", 0, "2c0101", c_easing_alt},
    {"ApplyEasing", 0, "2c0001", c_easing},
    {"SetOnDialogTopicEventHandler", 0, "3d013d", c_on_topic},
    {"SetOnQuestStageEventHandler", 0, "3d010e0181", c_on_stage},
    {"SetOnNoteAddedEventHandler", 0, "3d01", c_on_note},
    {"SetFormDescription", 0, "3d008282828282828282828282828282828282828282", c_set_description},
    {"GetFormDescription", 2, "3d", c_form_desc},
    {"SetMessageDisabled", 0, "3d01", c_disable_message},
    {"SetEnableParent", 0, "84", c_enable_parent},
    {"InjectUIComponent", 0, "00008282828282828282828282828282828282828282", c_inject_component},
    {"GetFilesInFolder", 3, "0080", c_files_in_folder},
    {"GetFoldersInFolder", 3, "0080", c_folders_in_folder},
    {"GetINISection", 3, "008081", c_ini_section},
    {"AssignKeyword", 0, "3d00", c_assign_keyword},
    {"HasKeyword", 0, "3d00", c_has_keyword},
    {"GetKeywordForms", 3, "00", c_keyword_forms},
    {"GetHasContact", 0, "3d", c_contact},
    {"GetMapMarkerRep", 1, "", c_marker_rep},
    {"SetMapMarkerRep", 0, "bd", c_set_marker_rep},
    {"SetMapMarkerName", 0, "00", c_marker_name},
    {"GetPCMovedCell", 0, "", c_cell_changed},
    {"GetMerchantContainer", 1, "", c_merchant},
    {"GetFollowers", 3, "", c_followers},
    {"SetOwnershipTemp", 0, "bdbd", c_owner_temp},
    {"SetLinkedReference", 0, "84", c_link_ref},
    {"SetLockedOut", 0, "0184", c_locked_out},
    {"GetActiveMenuMode", 0, "", c_active_menu},
    {"GetMenuTargetRef", 1, "01", c_menu_target},
    {"GetRecipeMenuSelection", 1, "", c_recipe_selection},
    {"GetPipBoyMode", 0, "", c_pip_mode},
    {"GetIsPoisoned", 0, "", c_poisoned},
    {"GetDebugModeState", 0, "01", c_debug_mode},
    {"IsPCInCombat", 0, "", c_combat_pc},
    {"IsCompassHostile", 0, "", c_compass_hostile},
    {"IsAttacking", 0, "", c_attacking},
    {"SetActorTiltAngle", 0, "0802", c_tilt},
    {"GetGroundMaterial", 0, "", c_ground},
    {"GetAlwaysRun", 0, "", c_get_run},
    {"SetAlwaysRun", 0, "0181", c_set_run},
    {"GetThresholdedActorValue", 0, "05", c_clamped_av},
    {"Lerp", 0, "020202", c_lerp},
    {"AuxiliaryVariableGetAsArray", 3, "00bd", c_aux_array},
    {"BaseAddItem", 0, "3d01bd", c_baseadd},
    {"BaseRemoveItem", 0, "3d01bd", c_baseremove},
    {"BaseGetItemCount", 0, "3dbd", c_basecount},
    {"GetBaseFactionRank", 0, "3dbd", c_base_rank},
    {"SetBaseFactionRank", 0, "3d01bd", c_set_rank},
    {"ToggleCreatureModel", 0, "0001bd", c_toggle_model},
    {"LeveledListHasFormDeep", 0, "3d3d", c_level_has},
    {"LeveledListRemoveForm", 0, "3d3d", c_level_remove},
    {"LeveledListReplaceForm", 0, "3d3d3d", c_level_replace},
    {"GetNumLevItems", 0, "3d", c_level_count},
    {"GetNthLevItemLevel", 0, "3d01", c_level_get},
    {"SetNthLevItemLevel", 0, "3d0101", c_level_set},
    {"SetObjectiveText", 0, "3d010082828282828282828282828282828282828282", c_set_objective},
    {"LNSetName", 0, "00bd", c_ln_name},
    {"GetValueAlt", 0, "bd", c_value_alt},
    {"GetCurrentWeather", 1, "", c_current_weather},
    {"GetOutgoingWeather", 1, "", c_outgoing_weather},
    {"GetWeatherTraitNumeric", 0, "3d01", c_weather_trait},
    {"SetImageSpaceTrait", 0, "3d0102", c_image_trait},
    {"SetImageSpaceModTrait", 0, "3d0102", c_image_mod_trait},
    {"SetWorldspaceImagespace", 0, "3dbd", c_world_image},
    {"GetGlobalVariable", 0, "13", c_global_read},
    {"SetGlobalValue", 0, "0002", c_global_write},
    {"SetBaseKarma", 0, "01bd", c_set_karma},
    {"GetActorVoiceType", 1, "bd", c_voice_type},
    {"SetCreatureDamage", 0, "01bd", c_creature_damage},
    {"SetHardcoreStageThreshold", 0, "3d01", c_hc_threshold},
    {"SetPerkFlag", 0, "3d0101", c_set_perk_flag},
    {"SetPerkLevel", 0, "3d01", c_set_perk_level},
    {"GetPerkLevel", 0, "3d", c_get_perk_level},
    {"SetCellFlag", 0, "3d0101", c_cell_flag},
    {"SetMessageFlags", 0, "3d01", c_message_flags},
    {"SetMessageDisplayTime", 0, "3d01", c_set_message_time},
    {"GetChallengeType", 0, "3d", c_challenge_type},
    {"GetChallengeInterval", 0, "3d", c_challenge_interval},
    {"SetChallengeInterval", 0, "3d01", c_set_challenge_interval},
    {"SetRecipeSubcategory", 0, "3d3d", c_recipe_category},
    {"GetRecipeOutputForms", 3, "3d", c_recipe_outputs},
    {"SetWeaponItemMod", 0, "3d01bd", c_weapon_item_mod},
    {"SetContainerRespawns", 0, "01bd", c_container_respawn},
    {"IsArmorAddon", 0, "3d", c_armor_addon},
    {"SetDelayElapsed", 0, "3d02", c_delay_elapsed},
    {"GetINIFloatOrDefault_Cached", 0, "008082", fme_showoff_read},
    {"ClearFileCacheShowOff", 0, "0001", fme_showoff_clear},
    {"SaveCachedIniFile", 0, "00", fme_showoff_save},
    {"RewardXPExact", 0, "01", c_exact_xp},
    {"SetJohnnyOnCompleteQuestEventHandler", 0, "013d81bd", c_complete},
    {"GetReferenceFlag", 0, "01", c_ref_flag},
    {"SetReferenceFlag", 0, "0101", c_change_ref_flag},
    {"SetPersistent", 0, "01", c_persist_ref},
    {"GetProjectileFlag", 0, "3d01", c_projectile_flag},
    {"SetProjectileFlag", 0, "3d0101", c_set_projectile_flag},
    {"SetWorldspaceFlag", 0, "3d0101", c_world_flag},
    {"GetProjectileExplosion", 1, "3d", c_get_proj_expl},
    {"SetProjectileExplosion", 0, "3dbd", c_set_proj_expl},
    {"GetAmmoProjectile", 1, "3d", c_ammo_proj},
    {"GetExplosionTraitNumeric", 0, "3d01", c_explosion_number},
    {"GetExplosionTraitForm", 1, "3d01", c_explosion_form},
    {"GetProjectileRefWeapon", 1, "", c_projectile_weapon},
    {"SetProjectileRefSource", 0, "84", c_proj_source_set},
    {"SetDetonationTimer", 0, "02", c_detonation},
    {"GetWeaponSound", 1, "3d01", c_sound_get},
    {"SetWeaponSound", 0, "3d01bd", c_sound_set},
    {"SetWeaponShellCasingModel", 0, "3d00", c_shell_model},
    {"GetNthPerkEntryFunction", 0, "2701", c_perk_function},
    {"GetNthPerkEntryValue2", 0, "2701", c_perk_get2},
    {"SetNthPerkEntryValue2", 0, "3d0102", c_perk_set2},
    {"GetNthEffectTraitNumeric", 0, "3d0101", c_effect_number},
    {"SetNthEffectBase", 0, "3d013d", c_effect_base_set},
    {"GetActorTemplateFlag", 0, "0199", c_template_mask},
    {"GetSkeletonModel", 2, "19", c_skeleton},
    {"GetIsRagdolled", 0, "", c_ragdolled},
    {"CrippleLimb", 0, "0184", c_cripple},
    {"GetActorsByProcessingLevel", 3, "01", c_actor_level_list},
    {"GetTempEffects", 3, "", c_temp_effects},
    {"SetItemRefCurrentHealth", 0, "0281", c_item_health},
    {"GetNoUnequip", 0, "", c_no_unequip},
    {"GetEquippedData", 3, "01", c_slot_data},
    {"SetEquippedData", 0, "018181", c_restore_slot},
    {"ar_Cat", 0, "010181", c_array_cat},
    {"RefMapArrayGetType", 0, "00bd", c_map_type},
    {"RefMapArrayGetFloat", 0, "00bd", c_map_float},
    {"RefMapArrayGetRef", 1, "00bd", c_map_ref},
    {"RefMapArraySetFloat", 0, "0002bd", c_map_set_float},
    {"RefMapArraySetRef", 0, "003dbd", c_map_set_ref},
    {"RefMapArrayGetKeys", 3, "00", c_map_keys},
    {"RefMapArrayDestroy", 0, "00", c_map_drop},
    {"EditorIDToFormID", 1, "00", c_editor_lookup},
    {"GetDefaultMessageTime", 0, "", c_message_time},
    {"SetJohnnyOnStopQuestEventHandler", 0, "013d81bd", c_stop_quest},
    {"SetJohnnyOnAddPerkEventHandler", 0, "013d81bd", c_add_perk},
    {"SetJohnnyOnRemovePerkEventHandler", 0, "013d81bd", c_remove_perk},
    {"SetOnActorValueChangeEventHandler", 0, "013d8181", c_player_av},
    {"SetOnProcessLevelChangeEventHandler", 0, "013d81bd81", c_proc_level},
    {"SetOnAnimActionEventHandler", 0, "3d013d01", c_anim_action},
    {"SetOnPlayGroupEventHandler", 0, "3d013d0a", c_play_group},
    {"SetOnRagdollEventHandler", 0, "3d01", c_on_ragdoll},
    {"SetOnCriticalHitEventHandler", 0, "3d01bdbdbd", c_on_crit},
    {"SetGameMainLoopCallback", 0, "3d818181", c_mainloop},
    {"SetOnKeyDownEventHandler", 0, "3d0181", c_keydown},
    {"SetOnKeyUpEventHandler", 0, "3d0181", c_keyup},
    {"SetJohnnyOnRenderUpdateEventHandler", 0, "013d8181", c_renderupdate},
    {"AddTileFromTemplate", 0, "008282828282828282828282828282828282828282", c_addtile},
    {"Console", 0, "008282828282828282828282828282828282828282", c_console},
    {"SetUIFloatGradual", 0, "0082828281", c_uigradual},
    {"ToggleHUDCursor", 0, "81", c_hudcursor},
    {"GetCursorPos", 0, "0881", c_getcursorpos},
    {"SetCursorPos", 0, "0202", c_setcursorpos},
    {"fAtan2", 0, "0202", c_fatan2},
    {"GetDistance3D", 0, "04", c_distance3d},
    {"GetDistance2D", 0, "04", c_distance2d},
    {"GetMaxOf", 0, "0202828282", c_maxof},
    {"GetMinOf", 0, "0202828282", c_minof},
    {"GetGlobalTimeMultiplier", 0, "", c_timemult},
    {"GetNumEffects", 0, "3d", c_numeffects},
    {"GetNthEffectBase", 1, "3d01", c_ntheffectbase},
    {"GetBaseEffectArchetype", 0, "3d", c_basearchetype},
    {"GetBaseEffectAV", 0, "3d", c_baseeffectav},
    {"GetBaseEffectFlag", 0, "3d01", c_baseeffectflag},
    {"GetEffectFlag", 0, "3d01", c_effectflag},
    {"GetAmmoTraitNumeric", 0, "3d01", c_ammotrait},
    {"GetNumAmmoEffects", 0, "3d", c_numammoeffects},
    {"GetNthAmmoEffect", 1, "3d01", c_nthammoeffect},
    {"GetAmmoEffectTraitNumeric", 0, "3d01", c_ammoeffecttrait},
    {"GetArmorClass", 0, "83", c_armorclass},
    {"GetInFactionList", 0, "25", c_in_faction_list},
    {"GetRadiationLevelAlt", 0, "", c_radiation},
    {"IsComponentLoaded", 0, "00", c_componentloaded},
    {"GetUIString", 2, "00", c_getuistring},
    {"ClickMenuButton", 0, "0081", c_clickmenubutton},
    {"SetWeaponOut", 0, "01", c_setweaponout},
    {"GetAshPileSource", 1, "", c_getashpilesource},
    {"GetDroppedRefs", 3, "", c_getdroppedrefs},
    {"EquipItemAlt", 0, "038181", fme_jip_equipitemalt},
    {"UnequipItemAlt", 0, "038181", fme_jip_unequipitemalt},
    {"DropAlt", 0, "328181", fme_jip_dropalt},
    {"DropMeAlt", 0, "8181", fme_jip_dropmealt},
    {"RemoveMeIRAlt", 0, "81819a", fme_jip_removemeiralt},
    {"RemoveItemTarget", 0, "321a8181", fme_jip_removeitemtarget},
    {"MoveToContainer", 0, "0481", fme_jip_movetocontainer},
    {"CastImmediate", 0, "0b86", fme_jip_castimmediate},
    {"StopSound", 0, "0c84", c_stopsound},
    {"FakeScriptEvent", 0, "00bd", c_fakescriptevent},
    {"DisableScriptedActivate", 0, "01", c_disablescriptedactivate},
    {"NONE", 0, "", c_none},   // JIP's empty opcodes, which DisableScriptedActivate relies on
    {"ToggleDisableSaves", 0, "0181", c_toggledisablesaves},
    {"GetActorValueAlt", 0, "01", c_getactorvaluealt},
    {"ySIGetTagTrait", 2, "00bd", c_ysigettagtrait},
    {"LNGetName", 2, "bd", c_lngetname},
    {"GetObjectDimensions", 0, "08", c_dimensions},
    {"GetPickupSound", 1, "3d", c_pickupsound},
    {"GetBodyPartName", 2, "3d01", c_bodypartname},
    {"HasScriptBlock", 0, "01bd", c_hasscriptblock},
    {"HasScriptCommand", 0, "01bd81", c_hasscriptcommand},
    {"GetObjectiveText", 2, "3d01", c_objectivetext},
    {"GetCalculatedWeaponDamage", 0, "bd", c_calcdamage},
    {"GetCalculatedWeaponDPS", 0, "bd", c_calcdps},
    {"GetActiveQuest", 1, "", c_activequest},
    {"FailQuest", 0, "0e", c_failquest},
    {"GetBodyPartData", 1, "3d", c_bodypartdata},
    {"IsInWater", 0, "", c_isinwater},
    {"GetWaterImmersionPerc", 0, "", c_immersion},
    {"GetActorVelocity", 0, "88", c_actorvelocity},
    {"GetContainerOpenSound", 1, "bd", c_contopensound},
    {"GetContainerCloseSound", 1, "bd", c_contclosesound},
    {"GetAllItems", 3, "81818181a5", c_getallitems},
    {"SortFormsByType", 3, "0101", c_sortformsbytype},
    {"GetTerrainHeight", 0, "0202", c_terrainheight},
    {"GetModINISetting", 0, "00", c_getmodini},
    {"SetModINISetting", 0, "0002", c_setmodini},
    {"GetMCMFloat", 0, "010100", c_getmcmfloat},
    {"SetMCMFloat", 0, "01010082", c_setmcmfloat},
    {"SetMCMString", 0,
     "01010000"
     "8282828282828282828282828282828282828282",
     c_setmcmstring},
    {"MessageExAlt", 0,
     "0200"
     "8282828282828282828282828282828282828282",
     c_messageexalt},
    {"IsInKillCam", 0, "", c_isinkillcam},
    {"IsSoundPlaying", 0, "0c84", c_issoundplaying},
    {"SetSoundTraitNumeric", 0, "0c0102", c_setsoundtraitnumeric},
    {"GetSoundTraitNumeric", 0, "0c01", c_getsoundtraitnumeric},
    {"SetSoundSourceFile", 0, "0c00", c_setsoundsourcefile},
    {"TogglePipBoyLight", 0, "81", c_togglepipboylight},
    {"ToggleVanityWheel", 0, "81", c_togglevanitywheel},
    {"GetCrosshairWater", 1, "", c_crosshairwater},
    {"GetProjectileRefSource", 1, "", c_projectilesource},
    {"WorldToScreen", 0, "2d2d2d02020201bd", c_worldtoscreen},
    {"TogglePipBoy", 0, "81", c_togglepipboy},
    {"GetCustomMapMarker", 1, "", c_custommapmarker},
    {"SendStealingAlarm", 0, "3d81", c_sendstealingalarm},
    {"IsCrimeOrEnemy", 0, "", c_iscrimeorenemy},
    {"IsIdlePlayingEx", 0, "3d", c_isidleplayingex},
    {"DeactivateAllHighlightsAlt", 0, "82", c_deactivatehighlights},
    {"GetEquippedItemRef", 1, "01", c_equippeditemref},
    {"SetMCMFloatMass", 0, "0101010082", c_setmcmfloatmass},
    {"SetMCMStringMass", 0,
     "0101010000"
     "8282828282828282828282828282828282",
     c_setmcmstringmass},
    {"SetMCMModList", 0, "01018181bd", c_setmcmmodlist},
    {"GetMCMListWidth", 0, "0101", c_getmcmlistwidth},
    {"GetHardcoreTracking", 0, "", c_gethctracking},
    {"GetAutoMove", 0, "", c_getautomove},
    {"GetWeaponRefModFlags", 0, "", c_weaponrefmodflags},
    {"GetInvRefsForItem", 3, "03", c_invrefsforitem},
    {"GetCurrentQuestObjectiveTeleportLinks", 3, "", c_objectivelinks},
    {"GetAllItemRefs", 3, "81818181a5", c_getallitemrefs},
    {"ToggleHardcoreTracking", 0, "01", c_togglehctracking},
    {"GetNVSEVersionFull", 0, "", c_nvseversionfull},
    {"GetGameDaysPassed", 0, "818181", c_gamedayspassed},
    {"SetGameHour", 0, "02", c_setgamehour},
    {"GetModName", 2, "0181", c_getmodname},
    {"IsFormOverridden", 0, "3d", c_isformoverridden},
    {"GetFormOverrideIndex", 0, "3d", c_formoverrideindex},
    {"SetFullNameAlt", 0, "00bd", c_setfullnamealt},
    {"MessageBoxExAlt", 0,
     "3d00"
     "8282828282828282828282828282828282828282",
     c_messageboxexalt},
    {"EnableTrigger", 0, "01", c_none1},
    {"DisableTrigger", 0, "01", c_none1},
    {"GetPerkModifier", 0, "0102bdbd", c_perkmodifier},
    {"SetNthPerkEntryValue1", 0, "3d0102", c_setperkvalue1},
    {"SetNthEffectTraitNumeric", 0, "0b010101", c_seteffecttrait},
    {"IsSpellTargetAlt", 0, "0b", c_isspelltarget},
    {"GetPCUsingIronSights", 0, "", c_ironsights},
    {"GetPCUsingScope", 0, "", c_usingscope},
    {"IsInAir", 0, "", c_isinair},
    {"GetInventoryWeight", 0, "81", c_invweight},
    {"SetSpeedMult", 0, "81", c_setspeedmult},
    {"GetPlayerCurrentAmmo", 1, "", c_currentammo},
    {"CallAfterSeconds_OLD", 0, "023d81", c_callafter},
    {"HoldControl", 0, "01", c_holdcontrol},
    {"ReleaseControl", 0, "01", c_releasecontrol},
    {"Clamp", 0, "020202", c_clamp},
    {"fTan", 0, "02", c_ftan},
    {"fSin", 0, "02", c_fsin},
    {"fCos", 0, "02", c_fcos},
    {"FileExists", 0, "0081", c_fileexists},
    {"SetOnHitEventHandler", 0, "3d01bd", c_onhit},
    {"SetOnHealthDamageEventHandler", 0, "3d013d", c_onhealth},
    {"SetOnFireWeaponEventHandler", 0, "3d01bd", c_onfire},
    {"GetHitAttacker", 1, "", c_hitattacker},
    {"GetHitWeapon", 1, "", c_hitweapon},
    {"GetHitProjectile", 1, "", c_hitprojectile},
    {"GetHitHealthDamage", 0, "", c_hithealth},
    {"GetHitBaseWeaponDamage", 0, "", c_hitbase},
    {"GetHitFatigueDamage", 0, "", c_hitfatigue},
    {"GetHitLimbDamage", 0, "", c_hitlimb},
    {"GetHitExtendedFlag", 0, "01", c_hitflag},
    {"UnloadUIComponent", 0, "00", c_unloadui},
    {"InjectUIXML", 0, "0000", c_injectxml},
    {"GetINIFloat", 0, "0080", c_getinifloat},
    {"SetINIFloat", 0, "002c80", c_setinifloat},
    {"GetINIString", 2, "0080", c_getinistring},
    {"SetINIString", 0, "000080", c_setinistring},
    {"AuxiliaryVariableGetFloat", 0, "0081bd", c_auxgetfloat},
    {"AuxiliaryVariableSetFloat", 0, "002c81bd", c_auxsetfloat},
    {"AuxiliaryVariableGetRef", 1, "0081bd", c_auxgetref},
    {"AuxiliaryVariableSetRef", 0, "003d81bd", c_auxsetref},
    {"AuxiliaryVariableGetString", 2, "0081bd", c_auxgetstring},
    {"AuxiliaryVariableSetString", 0, "000081bd", c_auxsetstring},
    {"AuxiliaryVariableGetType", 0, "0081bd", c_auxgettype},
    {"AuxiliaryVariableGetSize", 0, "00bd", c_auxsize},
    {"AuxiliaryVariableErase", 0, "0081bd", c_auxerase},
    {"AuxiliaryVariableEraseAll", 0, "01bd", c_auxeraseall},
    {"GetController", 0, "", c_none},
    {"GetLeftStickX", 0, "", c_none},
    {"GetLeftStickY", 0, "", c_none},
    {"GetRightStickX", 0, "", c_none},
    {"GetRightStickY", 0, "", c_none},
    {"GetLeftTrigger", 0, "", c_none},
    {"GetRightTrigger", 0, "", c_none},
    {"GetPressedButtons", 0, "", c_none},
    {"IsButtonPressed", 0, "01", c_none1},
    {"EnableButton", 0, "01", c_none1},
    {"DisableButton", 0, "01", c_none1},
    {"IsButtonDisabled", 0, "01", c_none1},
    {"IsStickDisabled", 0, "01", c_none1},
    {"SetStickDisabled", 0, "0101", c_none2},
    // Project Nevada (pn_nvse.dll), its parameters as its own plugin registers them
    {"PN_GetProjectileExplosion", 1, "bd", c_pn_proj_explosion},
    {"PN_GetExplosionDamage", 0, "bd", c_pn_explosion_damage},
    {"PN_GetExplosionForce", 0, "bd", c_pn_explosion_force},
    {"PN_SetExplosionDamage", 0, "02bd", c_pn_set_explosion_damage},
    {"PN_SetExplosionForce", 0, "02bd", c_pn_set_explosion_force},
    {"PN_ListClear", 0, "3d", c_pn_listclear},
    {"PN_GetConditionDamagePenalty", 0, "", c_pn_get_cond_dmg},
    {"PN_SetConditionDamagePenalty", 0, "02", c_pn_set_cond_dmg},
    // Just Assorted Mods: the JIP LN NVSE and JohnnyGuitar NVSE commands it calls
    {"SetIdleAnimPath", 0, "3d00", c_setidleanimpath},
    {"StopIdle", 0, "", c_stopidle},
    {"GetNifBlockTranslation", 3, "008181", c_getnifblocktranslation},
    {"GetAnimSequenceFrequency", 0, "00", c_getanimseqfrequency},
    {"PlayAnimSequence", 0, "0080", c_playanimsequence},
    {"RefreshItemsList", 0, "", c_refreshitemslist},
    {"GetSelectedItemRef", 1, "", c_getselecteditemref},
    {"ShowQuantityMenu", 0, "3d0181", c_showquantitymenu},
    {"HighlightBodyPartAlt", 0, "82", c_highlightbodypartalt},
    // Tale of Two Wastelands (Phase 1: startup checks)
    {"GetIsLAA", 0, "", c_getislaa},
    {"IsDLLLoaded", 0, "0081", c_isdllloaded},
    // Tale of Two Wastelands (Phase 2: ShowOff, TTW NVSE, JohnnyGuitar, core JIP LN)
    {"GetActorHasBaseFlag", 0, "0199", c_getactorhasbaseflag},
    {"TTW_ShowGeneProjector", 0, "", c_ttw_showgeneprojector},
    {"TTW_GetPlugins", 3, "", c_ttw_getplugins},
    {"TTW_EnableRadioFix", 0, "01", c_ttw_enableradiofix},
    {"InitExtraMiscStat", 0, "00", c_initextramiscstat},
    {"GetExtraMiscStat", 0, "00", c_getextramiscstat},
    {"ModExtraMiscStat", 0, "0001", c_modextramiscstat},
    {"GetQuestFailed", 0, "0e", c_getquestfailed},
    {"GetActorValueModifier", 0, "0581", c_getavmod},
    {"GetFormFromMod", 1, "0000", c_getformfrommod},
    {"GetKiller", 1, "", c_getkiller},
    {"GetCurrentAmmo", 1, "", c_getcurrentammo},
    {"GetCreatureType", 0, "99", c_getcreaturetype},
    {"GetCellImageSpace", 1, "3d", c_getcellimagespace},
    {"GetPerkFlag", 0, "2701", c_getperkflag},
    {"GetPerkEntryCount", 0, "27", c_getperkentrycount},
    {"GetNthPerkEntryType", 0, "2701", c_getnthperkentrytype},
    {"GetPlayerPerks", 3, "", c_getplayerperks},
    {"GetLoadedTypeArray", 3, "0181", c_getloadedtypearray},
    {"GetTeammates", 3, "", c_getteammates},
    {"GetDestructionDataNumStages", 0, "3d", c_getdestrnumstages},
    {"SetObjectEffect", 0, "3dbd", c_setobjecteffect},
    {"SetExplosionTraitForm", 0, "3d01bd", c_setexplosiontraitform},
    {"DisableNavMeshAlt", 0, "3d", c_disablenavmeshalt},
    {"EnableNavMeshAlt", 0, "3d", c_enablenavmeshalt},
    {"GetItemRefCurrentHealth", 0, "81", c_getitemrefhealth},
    {"AddItemAlt", 0, "3281828181", fme_jip_additemalt},
    {"MoveToEditorPosition", 0, "81", c_movetoeditorpos},
    // Tale of Two Wastelands (Phase 2B: remaining 13 JIP LN utilities)
    {"IsAnimPlayingEx", 0, "01818181", c_isanimplayingex},
    {"IsMusicPlaying", 0, "bd", c_ismusicplaying},
    {"SetMusicState", 0, "01", c_setmusicstate},
    {"ToggleCraftingMessages", 0, "81", c_togglecraftingmessages},
    {"AttachAshPileEx", 0, "3d", c_attachashpileex},
    {"MarkActivatorAshPile", 0, "3d", c_markactivatorashpile},
    {"SetTerminalUIModel", 0, "3d80", c_setterminalmodel},
    {"PushObject", 0, "0202020284", c_pushobject},
    {"GetCombatDisabled", 0, "", c_getcombatdisabled},
    {"SetCombatDisabled", 0, "0186", c_setcombatdisabled},
    {"SetInteractionDisabled", 0, "0195", c_setinteractiondisabled},
    {"ScriptWait", 0, "01", c_scriptwait},
    {"DonnerReedKuruParty", 0, "01", c_donnerreedkuruparty},
    // Tale of Two Wastelands (Phase 3: JIP LN event handlers + GetProjectileRefImpactRef)
    {"SetOnMenuOpenEventHandler", 0, "3d0181", c_onmenuopen},
    {"SetOnMenuCloseEventHandler", 0, "3d0181", c_onmenuclose},
    {"SetOnProjectileImpactEventHandler", 0, "3d013d", c_onprojimpact},
    {"GetProjectileRefImpactRef", 1, "", c_projimpactref},
    {"SetOnCraftingEventHandler", 0, "3d01", c_oncrafting},
    {"SetOnLocationDiscoverEventHandler", 0, "3d01", c_onlocdiscover},
    {"SetOnUseAidItemEventHandler", 0, "3d013d", c_onuseaid},
    // Tale of Two Wastelands (Phase 4: optional patches, unique items, Rock-It Launcher)
    {"GetOptionalPatch", 0, "00", c_getoptionalpatch},
    {"SetOptionalPatch", 0, "0001", c_setoptionalpatch},
    {"ToggleItemUnique", 0, "3d01", c_toggleitemunique},
    {"InitRockItLauncher", 0, "03", c_initrockitlauncher},
    // ShowOff NVSE 1.82+
    {"ToANSIChar", 2, "0181", c_toansichar},
    {"GetSpellUsageNumEx", 0, "3d", c_getspellusagenumex},
    // VNV Extended Phase 2A: movement, sleep/wait, AuxStringMapArray and MCMExtender commands
    {"ReleaseButton", 0, "01", c_release_button},
    {"IsHostilesNearby", 0, "", c_is_hostiles_nearby},
    {"IsAiming", 0, "", c_is_aiming},
    {"IsBlockingOrAiming", 0, "", c_is_blocking_or_aiming},
    {"GetSleepWaitMenuState", 0, "", c_get_sleep_wait_menu_state},
    {"AuxStringMapArrayGetSize", 0, "00bd", c_auxsmap_size},
    {"AuxStringMapArrayGetValueType", 0, "0000bd", c_auxsmap_type},
    {"AuxStringMapArrayGetFloat", 0, "0000bd", c_auxsmap_getflt},
    {"AuxStringMapArrayGetRef", 1, "0000bd", c_auxsmap_getref},
    {"AuxStringMapArrayGetString", 2, "0000bd", c_auxsmap_getstr},
    {"AuxStringMapArrayGetKeys", 3, "00bd", c_auxsmap_keys},
    {"AuxStringMapArrayGetAsArray", 3, "00bd", c_auxsmap_asarr},
    {"AuxStringMapArraySetFromArray", 0, "0001bd", c_auxsmap_fromarr},
    {"AuxStringMapArraySetFloat", 0, "000002bd", c_auxsmap_setflt},
    {"AuxStringMapArraySetRef", 0, "00003dbd", c_auxsmap_setref},
    {"AuxStringMapArraySetString", 0, "000000bd", c_auxsmap_setstr},
    {"AuxStringMapArrayEraseKey", 0, "0000bd", c_auxsmap_erase},
    {"AuxStringMapArrayDestroy", 0, "00bd", c_auxsmap_destroy},
    {"GetJohnnyPatch", 0, "01", c_get_johnny_patch},
    {"GetStringSetting", 2, "00", c_get_string_setting},
    {"IsBaseForm", 0, "bd", c_is_base_form},
    {"SetGlobalVariable", 0, "1302", c_set_global_variable},
    {"SetValueAlt", 0, "3d01", c_set_value_alt},
    {"ClickMenuTile", 0, "00", c_click_menu_tile},
    {"SetScriptDisabled", 0, "3d01", c_set_script_disabled},
    {"GetStringUIDimensions", 0, "0001022d2d2d", c_get_string_ui_dimensions},
    {"ListAddArray", 0, "00018181", fme_list_add_array},
    {"RunScriptSnippet", 0, "01008282828282828282828282828282828282828282", c_run_script_snippet},
    // VNV Extended Phase 2B: PipBoyUITweaks and UII commands
    {"GetBaseActorValueAlt", 0, "05bd", c_get_base_actor_value_alt},
    {"GetLevelUpMenuPoints", 0, "01", c_get_level_up_menu_points},
    {"GetEquippedItemRefs", 3, "81", c_get_equipped_item_refs},
    {"GetEquippedWeaponRef", 1, "", c_get_equipped_weapon_ref},
    {"GetCalculatedEquippedWeight", 0, "8181", c_get_calculated_equipped_weight},
    {"GetCalculatedItemValue", 0, "", c_get_calculated_item_value},
    {"GetArmorEffectiveDT", 0, "", c_get_armor_effective_dt},
    {"GetArmorEffectiveDR", 0, "", c_get_armor_effective_dr},
    {"GetAddictionEffect", 1, "3d", c_get_addiction_effect},
    {"GetAddictionChance", 0, "3d", c_get_addiction_chance},
    {"GetIngestibleFlag", 0, "3d01", c_get_ingestible_flag},
};
static uint8_t ret_of[0x8000];
int fme_knvse_ret_type(uint16_t op);   // fme_knvse.c
int fme_plugin_ret_type(uint16_t op) {
    int k = fme_knvse_ret_type(op);
    if (k >= 0) return k;
    return op < 0x8000 ? ret_of[op] : 0;
}
static const struct { const char *name, *alias; } plugin_aliases[] = {
    {"AttachExtraCamera", "AttachCam"},
    {"ProjectExtraCamera", "ProjCam"},
    {"SetJohnnyOnCrosshairEventHandler", "SetOnCrosshairEventHandler"},
    {"GetWeaponHasFlag", "WeaponHasFlag"},
    {"ApplyEasingAlt", "EaseAlt"},
    {"HasINISetting_Cached", "HasINISettingC"},
    {"RefMapArrayErase", "RefMapErase"},
    {"GetFilesInFolder", "GetFiles"},
    {"GetIsPlayerOverencumbered", "IsPCOverencumbered"},
    {"AuxiliaryVariableGetAsArray", "AuxVarGetAsArr"},
    {"AuxiliaryVariableSetFromArray", "AuxVarSetFromArr"},
    {"AuxiliaryVariableGetRef", "AuxVarGetRef"},
    {"AuxiliaryVariableSetRef", "AuxVarSetRef"},
    {"AuxiliaryVariableGetSize", "AuxVarSize"},
    {"AuxiliaryVariableGetType", "AuxVarType"},
    {"GetNifBlockScale", "GetNifScale"},
    {"ReloadEquippedModels", "ReloadModels"},
    {"SetOnAuxTimerUpdateHandler", "SetOnTimerUpdateHandler"},
    {"SetJohnnyOnKeyboardControllerSelectionChangeEventHandler", "SetOnKBCTrlUIDeltaHandler"},
    {"AuxiliaryVariableGetString", "AuxVarGetStr"},
    {"AuxiliaryVariableSetString", "AuxVarSetStr"},
    {"RefMapArrayGetString", "RefMapGetStr"},
    {"RefMapArraySetString", "RefMapSetStr"},
    {"SetGameMainLoopCallback", "SGMLC"},
    {"SetJohnnyOnSettingsUpdateEventHandler", "SetOnSettingsUpdateEventHandler"},
    {"SetOnAuxTimerStopHandler", "SetOnTimerStopHandler"},
    {"GetINIStringOrDefault_Cached", "GetINIString_Cached"},
    {"ReadFromJSONFile", "ReadFromJSON"},
    {"GetThresholdedActorValue", "GetThresholdAV"},
    {"AuxiliaryVariableErase", "AuxVarErase"},
    {"AuxiliaryVariableGetFloat", "AuxVarGetFlt"},
    {"AuxiliaryVariableSetFloat", "AuxVarSetFlt"},
    {"GetINIFloatOrDefault_Cached", "GetINIFloat_Cached"},
    {"ClearFileCacheShowOff", "CloseFileSO"},
    {"SaveCachedIniFile", "SaveCachedIni"},
    {"GetReferenceFlag", "GetRefFlag"},
    {"SetReferenceFlag", "SetRefFlag"},
    {"GetDefaultMessageTime", "GetDMT"},
    {"GetEquippedData", "GetEqData"},
    {"SetEquippedData", "SetEqData"},
    {"RefMapArrayGetType", "RefMapGetType"},
    {"RefMapArrayGetFloat", "RefMapGetFlt"},
    {"RefMapArrayGetRef", "RefMapGetRef"},
    {"RefMapArraySetFloat", "RefMapSetFlt"},
    {"RefMapArraySetRef", "RefMapSetRef"},
    {"RefMapArrayGetKeys", "RefMapKeys"},
    {"RefMapArrayDestroy", "RefMapDestroy"},
    {"SetJohnnyOnStopQuestEventHandler", "SetOnStopQuestEventHandler"},
    {"SetJohnnyOnCompleteQuestEventHandler", "SetOnCompleteQuestEventHandler"},
    {"SetJohnnyOnAddPerkEventHandler", "SetOnAddPerkEventHandler"},
    {"SetJohnnyOnRemovePerkEventHandler", "SetOnRemovePerkEventHandler"},
    {"StewVal", "StewieGetValue"},
    {"AuxStringMapArrayGetSize", "AuxStringMapGetSize"},
    {"AuxStringMapArrayGetValueType", "AuxStringMapGetType"},
    {"AuxStringMapArrayGetFloat", "AuxStringMapGetFlt"},
    {"AuxStringMapArrayGetRef", "AuxStringMapGetRef"},
    {"AuxStringMapArrayGetString", "AuxStringMapGetStr"},
    {"AuxStringMapArrayGetKeys", "AuxStringMapGetKeys"},
    {"AuxStringMapArrayGetAsArray", "AuxStringMapGetAsArr"},
    {"AuxStringMapArraySetFromArray", "AuxStringMapSetFromArr"},
    {"AuxStringMapArraySetFloat", "AuxStringMapSetFlt"},
    {"AuxStringMapArraySetRef", "AuxStringMapSetRef"},
    {"AuxStringMapArraySetString", "AuxStringMapSetStr"},
    {"AuxStringMapArrayEraseKey", "AuxStringMapEraseKey"},
    {"AuxStringMapArrayDestroy", "AuxStringMapDestroy"},
    {"GetFormFromMod", "GFFM"},
};
// fills cmd (and p: up to 22 parameters) when this file implements the command
int fme_plugin_impl(const char *name, uint16_t op, FMECommand *cmd, FMEParam *p) {
    fx = fme_api();
    for (size_t i = 0; i < sizeof impl / sizeof impl[0]; i++)
        if (!strcasecmp(impl[i].name, name)) {
            int n = 0;
            for (const char *h = impl[i].params; h[0] && h[1] && n < 22; h += 2) {
                unsigned b;
                sscanf(h, "%2x", &b);
                if ((b & 0x7f) == 0x2c)
                    b = (b & 0x80) | 0x02;   // NVSE's double: the game's reader has no such type, a float does
                p[n++] = (FMEParam){"", b & 0x7f, (b & 0x80) != 0};
            }
            cmd->nparams = n;
            cmd->params = p;
            cmd->execute = impl[i].fn;
            for (size_t j = 0; j < sizeof plugin_aliases / sizeof plugin_aliases[0]; ++j)
                if (!strcasecmp(name, plugin_aliases[j].name)) cmd->short_name = plugin_aliases[j].alias;
            if (op < 0x8000) ret_of[op] = (uint8_t)impl[i].ret;
            return cmd->execute == fme_showoff_read || cmd->execute == fme_showoff_clear || cmd->execute == fme_showoff_save ||
                   cmd->execute == fme_stew_val || cmd->execute == fme_read_json || cmd->execute == fme_showoff_string ||
                   cmd->execute == fme_list_add_array ? 2 : 1;
        }
    int fme_knvse_impl(const char *, uint16_t, FMECommand *, FMEParam *);   // kNVSE's (fme_knvse.c)
    return fme_knvse_impl(name, op, cmd, p);
}
int fme_plugin_has(const char *name) {   // for the mod manager's compatibility report
    for (size_t i = 0; i < sizeof impl / sizeof impl[0]; i++)
        if (!strcasecmp(impl[i].name, name)) return 1;
    int fme_knvse_has(const char *);
    for (size_t j = 0; j < sizeof plugin_aliases / sizeof plugin_aliases[0]; ++j)
        if (!strcasecmp(name, plugin_aliases[j].alias)) return 1;
    return fme_knvse_has(name);
}
