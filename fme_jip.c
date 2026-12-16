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
#include <time.h>
#include <math.h>
#include <unistd.h>
#include <dirent.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
double fme_call_script(uint32_t id, const double *args, int n, uint32_t this_obj);   // fme_expr.c
int rt_dinput_key_down(int dik);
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
static void later_frame(void);
static void events_dispatch(void);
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
static void msgbox_frame(void);
void fme_events_frame(void) {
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
        }
    }
    {
        extern pthread_t fme_game_thread;
        extern int fme_game_thread_set;
        fme_game_thread = pthread_self();
        fme_game_thread_set = 1;
    }
    if (!fx) return;
    hud_cursor_frame();
    later_frame();
    events_dispatch();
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
    char file[128], sec[64], key[64], val[256];
} IniVal;
static IniVal *ini;
static int nini, cini;
static char ini_loaded[32][128];
static int nloaded;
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
    return v;
}
static void ini_load(const char *file) {
    for (int i = 0; i < nloaded; i++)
        if (!strcasecmp(ini_loaded[i], file)) return;
    if (nloaded < 32) snprintf(ini_loaded[nloaded++], 128, "%s", file);
    char p[1500], line[600], sec[64] = "";
    ini_path(file, p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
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
        snprintf(ini_find(file, sec, k, 1)->val, 256, "%s", v);
    }
    fclose(f);
}
static void ini_save(const char *file) {
    char p[1500];
    ini_path(file, p, sizeof p);
    FILE *f = fopen(p, "w");
    if (!f) {
        char d[1400];
        snprintf(d, sizeof d, "%s/Data/Config", rt_game_dir);
        extern int mkdir(const char *, unsigned short);
        mkdir(d, 0755);
        f = fopen(p, "w");
    }
    if (!f) return;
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
}
// "Section:Key" and the file (default: the calling plugin's name with .ini)
static IniVal *ini_arg(const FMECall *c, const char *path, const FMEArg *file, int make, char *fname, size_t fn) {
    if (file && file->type != FME_PARAM_ABSENT && file->s[0])
        snprintf(fname, fn, "%s", file->s);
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
enum { AUX_NONE, AUX_FLOAT, AUX_REF, AUX_STR };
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
    char prefab[160], menu[64];
} Prefab;
static Prefab prefabs[128];
static int nprefabs = -1;
static int plugin_loaded(const char *name) {
    uint32_t dh = rds32(0x011c3f2cu), n = dh ? rds32(dh + 0x218) : 0;
    if (!n) return 1;   // asked before the plugins are loaded: taken as there
    for (uint32_t i = 0; i < n && i < 255; i++) {
        uint32_t f = rds32(dh + 0x21c + 4 * i);
        if (f && !strcasecmp((const char *)gp(f + 0x20), name)) return 1;
    }
    return 0;
}
static void prefabs_read(void) {
    nprefabs = 0;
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
                line[strcspn(line, "\r\n")] = 0;
                char *sep = strstr(line, "::");
                if (!sep) continue;
                if (!fgets(cond, sizeof cond, f)) cond[0] = 0;
                cond[strcspn(cond, "\r\n")] = 0;
                int ok = !strcasecmp(cond, "true") ||
                         (strlen(cond) > 4 && cond[strlen(cond) - 4] == '.' && plugin_loaded(cond));
                if (!ok || nprefabs >= 128) continue;
                *sep = 0;
                Prefab *pf = &prefabs[nprefabs++];
                for (char *q = line; *q; q++)
                    if (*q == '\\') *q = '/';
                snprintf(pf->prefab, sizeof pf->prefab, "%s", line);
                snprintf(pf->menu, sizeof pf->menu, "%s", sep + 2);
            }
            fclose(f);
        }
        if (d) closedir(d);
    }
    if (nprefabs) fx->log("menu extensions: %d prefabs listed in Data/uio", nprefabs);
}
// hooks.txt, Tile::ParseFile's entry (name, data, size; cdecl). When the game is about to read a menu's XML file, the
// prefabs listed for that menu are put inside it, before its closing tag, as UIO's include lines would: the menu's
// text is fetched the way the function would (Menu::GetXML, then the game's own includes), the prefab files are
// added, and the function is handed the result as its in-memory data.
#define FNV_MENU_GETXML 0x00a1c9b0u    // Menu::GetXML(name, 0) (cdecl): {length, text}
#define FNV_XML_INCLUDES 0x00a02d40u   // Tile::InsertIncludedFiles(file) (cdecl)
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
    if (file) fx->call(FNV_XML_INCLUDES, 1, &file);
    *c = saved;
    uint32_t len = file ? rds32(file) : 0, text = file ? rds32(file + 4) : 0;
    if (!len || !text) return;
    const char *t = gp(text);
    // which menu this is: <menu name="...">
    const char *m = NULL;
    for (uint32_t i = 0; i + 5 < len; i++)
        if (t[i] == '<' && !strncasecmp(t + i, "<menu", 5)) {
            m = t + i;
            break;
        }
    const char *q = m ? memchr(m, '"', len - (size_t)(m - t)) : NULL;
    if (!q) return;
    char menu[64];
    size_t ml = 0;
    for (q++; q < t + len && *q != '"' && ml < 63; q++)
        menu[ml++] = *q;
    menu[ml] = 0;
    long close = -1;
    for (long i = (long)len - 7; i >= 0; i--)
        if (!strncasecmp(t + i, "</menu>", 7)) {
            close = i;
            break;
        }
    if (close < 0) return;
    char *add = NULL;
    size_t al = 0;
    int n = 0;
    for (int i = 0; i < nprefabs; i++) {
        if (strcasecmp(prefabs[i].menu, menu)) continue;
        char p[1700];
        snprintf(p, sizeof p, "%s/Data/menus/prefabs/%s", rt_game_dir, prefabs[i].prefab);
        FILE *f = fopen(p, "rb");
        if (!f) {
            fx->log("menu extension %s for %s: file not found", prefabs[i].prefab, menu);
            continue;
        }
        fseek(f, 0, SEEK_END);
        long fl = ftell(f);
        fseek(f, 0, SEEK_SET);
        add = realloc(add, al + (size_t)fl + 2);
        al += fread(add + al, 1, (size_t)fl, f);
        add[al++] = '\n';
        fclose(f);
        n++;
    }
    if (!n) return;
    held = gcalloc(1, len + (uint32_t)al + 16);
    char *o = gp(held);
    memcpy(o, t, (size_t)close);
    memcpy(o + close, add, al);
    memcpy(o + close + al, t + close, len - (size_t)close);
    free(add);
    wrs32(c->esp + 8, held);
    wrs32(c->esp + 0xc, len + (uint32_t)al);
    fx->log("menu extensions: %d prefabs added to %s (%s)", n, menu, (const char *)gp(name));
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
    ARGS(1);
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
static int c_armorclass(const FMECall *c,
                        double *r) {   // 1 light, 2 medium, 3 heavy (the biped flags at +0x78: 0x08 medium, 0x80 heavy)
    ARGS(1);
    uint32_t f = a[0].u;
    if (!f || rds8(f + 4) != 24) return 1;
    uint8_t fl = rds8(f + 0x78);
    *r = fl & 0x80 ? 3 : fl & 0x08 ? 2 : 1;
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
static int c_clickmenubutton(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t times = HAS(1) ? a[1].u : 1, tile = 0, menu = 0;
    if (!menu_mode() || !times) return 1;
    char path[256];
    snprintf(path, sizeof path, "%s", a[0].s);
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
        if (!tile) return 1;
        menu = fx->call_this(FNV_TILE_MENU, tile, 0, NULL);
        uint32_t g = gstrdup("id"), trait = fx->call(FNV_TILE_TRAIT, 1, &g);
        gfree(g);
        uint32_t v = fx->call_this(0x00a00f30u /* Tile::GetValue(trait) */, tile, 1, &trait);
        if (v) id = (int32_t)rdsf(v + 8);
    }
    if (!menu) return 1;
    // a list entry is only taken when the pointer is over it (the menu keeps the entry under the pointer); tests run
    // without a mouse say so first, as the pointer would (the menu's 5th virtual)
    static int hovers = -1;
    if (hovers < 0) hovers = getenv("FME_CLICK_HOVERS") != NULL;
    while (times--) {
        uint32_t args[2] = {(uint32_t)id, tile};
        if (hovers && tile) fx->call_this(rds32(rds32(menu) + 0x10), menu, 2, args);
        fx->call_this(rds32(rds32(menu) + 0xc), menu, 2, args);
    }
    *r = 1;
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
    if (d && rds32(d) == VT_ONE_VALUE) {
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
static int c_isspelltarget(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t actor = c->this_obj;
    if (!is_actor(actor) || !a[0].u) return 1;
    uint32_t mt = fx->call_this(rds32(rds32(actor) + 4 * 103), actor, 0, NULL);
    if (!mt) return 1;
    uint32_t ha[2] = {a[0].u, 1};
    *r = (fx->call_this(FNV_HAS_SPELL, mt, 2, ha) & 0xff) != 0;
    return 1;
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
    ev_now_raw(c, EV_MENU_OPEN, 0, menu_id, 0);
}
void fme_ev_menu_close(CPU *c, uint32_t menu_id) {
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
void fme_nosave_reset(void) {
    n_nosave = 0;
    fme_ttw_util_reset();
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
    if (!f) f = c->this_obj;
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
    if (!ptr_ok(node) || depth > 24 || !name || !name[0]) return 0;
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
// GetNifBlockTranslation blockName [pcNode] [getWorld]: the block's translation as a three-float array, 0 when the
// reference has no 3D or no such block (JIP's own answers). pcNode 1 asks the player's first-person model, which
// here is still the reference's own 3D.
static int c_getnifblocktranslation(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t block = nif_find_block(nif_root(c->this_obj), a[0].s, 0);
    if (!block) return 1;
    uint32_t off = HAS(2) && a[2].u ? 0x8cu : 0x58u;   // the world translate, or the local one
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

static int opt_patch_find(const char *name) {
    for (int i = 0; i < n_opt_patches; i++)
        if (!strcasecmp(opt_patches[i].name, name)) return i;
    return -1;
}
static void opt_patch_set_raw(const char *name, int val) {
    if (!name || !name[0]) return;
    int i = opt_patch_find(name);
    if (i < 0) {
        if (n_opt_patches >= 128) return;
        i = n_opt_patches++;
        snprintf(opt_patches[i].name, sizeof opt_patches[i].name, "%s", name);
    }
    opt_patches[i].val = val;
}
static void opt_patches_init(void) {
    if (opt_patches_loaded) return;
    opt_patches_loaded = 1;
    static const char *const defaults[] = {
        "bEnableFO3Repair",    "uNPCPerks",         "bIgnoreDTDRFix",    "bProjImpactDmgFix",
        "bGameDaysPassedFix",  "bHardcoreNeedsFix", "bNoFailedScriptLocks", "bDoublePrecision",
        "bVoiceModulationFix", "bCreatureSpreadFix", "bEnableBigGuns",   "bLocalizedDTDR",
        "bQttSelect",          "bEnableMines",
    };
    for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
        opt_patch_set_raw(defaults[i], 0);
    if (rt_game_dir[0]) {
        char p[1500];
        snprintf(p, sizeof p, "%s/Data/NVSE/Plugins/jip_ln_nvse.ini", rt_game_dir);
        FILE *f = fopen(p, "r");
        if (f) {
            char line[512];
            int in_patches = 0;
            while (fgets(line, sizeof line, f)) {
                line[strcspn(line, "\r\n")] = 0;
                char *t = line + strspn(line, " \t");
                if (!*t || *t == ';' || *t == '#') continue;
                if (*t == '[') {
                    char *e = strchr(t, ']');
                    in_patches = e && (size_t)(e - t - 1) == 7 && !strncasecmp(t + 1, "Patches", 7);
                    continue;
                }
                if (!in_patches) continue;
                char *eq = strchr(t, '=');
                if (!eq) continue;
                *eq = 0;
                char *ke = eq;
                while (ke > t && (ke[-1] == ' ' || ke[-1] == '\t'))
                    *--ke = 0;
                char *v = eq + 1;
                v += strspn(v, " \t");
                if (*t && *v) opt_patch_set_raw(t, (int)strtol(v, NULL, 0));
            }
            fclose(f);
        }
    }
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

// name, what it returns (0 number, 1 form, 2 string, 3 array), parameter types (hex: the game's type IDs, +0x80
// optional), code
static const struct {
    const char *name;
    int ret;
    const char *params;
    FMEExecute fn;
} impl[] = {
    {"SetGameMainLoopCallback", 0, "3d818181", c_mainloop},
    {"SetOnKeyDownEventHandler", 0, "3d0181", c_keydown},
    {"SetOnKeyUpEventHandler", 0, "3d0181", c_keyup},
    {"SetJohnnyOnRenderUpdateEventHandler", 0, "013d8181", c_renderupdate},
    {"AddTileFromTemplate", 0, "008282828282828282828282828282828282828282", c_addtile},
    {"Console", 0, "008282828282828282828282828282828282828282", c_console},
    {"SetUIFloatGradual", 0, "0082828281", c_uigradual},
    {"ToggleHUDCursor", 0, "81", c_hudcursor},
    {"GetCursorPos", 0, "08", c_getcursorpos},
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
    {"GetArmorClass", 0, "3d", c_armorclass},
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
};
static uint8_t ret_of[0x8000];
int fme_knvse_ret_type(uint16_t op);   // fme_knvse.c
int fme_plugin_ret_type(uint16_t op) {
    int k = fme_knvse_ret_type(op);
    if (k >= 0) return k;
    return op < 0x8000 ? ret_of[op] : 0;
}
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
            if (op < 0x8000) ret_of[op] = (uint8_t)impl[i].ret;
            return 1;
        }
    int fme_knvse_impl(const char *, uint16_t, FMECommand *, FMEParam *);   // kNVSE's (fme_knvse.c)
    return fme_knvse_impl(name, op, cmd, p);
}
int fme_plugin_has(const char *name) {   // for the mod manager's compatibility report
    for (size_t i = 0; i < sizeof impl / sizeof impl[0]; i++)
        if (!strcasecmp(impl[i].name, name)) return 1;
    int fme_knvse_has(const char *);
    return fme_knvse_has(name);
}
