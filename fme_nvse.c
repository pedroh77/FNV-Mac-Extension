// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE's script commands on FME: every NVSE command is registered at NVSE's own opcode (nvse_cmds.inc), so scripts
// compiled for NVSE (mods ship them compiled) find their commands where they expect them. The commands implemented
// here run natively; the rest are inert for now (they succeed and return 0; each logs once when first used).
// GetNVSEVersion reports 6, as xNVSE 6 does on Windows; FME_NVSE_VERSION sets another value (0: mods that check for
// NVSE see it missing). GetNVSERevision / GetNVSEBeta report 4 / 9 (6.4.9, matching GetNVSEVersionFull), or 0 when 0.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt32.h"
#include "fme.h"
#include "nvse_cmds.inc"
#include "fme_compat.h"

const FMEInterface *fme_api(void);
int fme_import_console(uint16_t op, const char *name);
int rt_dinput_key_down(int dik);
int fme_key_down(int dik);   // fme_jip.c: the keyboard, plus keys FME_AUTORUN holds
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
#define REF_BASE(r) rds32((r) + 0x20)   // TESObjectREFR: PlacedObjectInfo, its placed object first
#define FT_REFR 58
#define FT_LAST_REF 64   // REFR, ACHR, ACRE and the placed projectiles (PMIS PGRE PBEA PFLA)
#define FT_FLST 85
static int is_ref(uint32_t f) {
    return f && FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF;
}
static void ret_form(double *r, uint32_t form) {
    uint32_t id = form ? FORM_ID(form) : 0;
    *r = 0;
    memcpy(r, &id, 4);
}

// ---- arguments: by the command's own parameter list ----
#define ARGS(n)                                                                                                        \
    FMEArg a[n];                                                                                                       \
    if (!fx->extract_args(c, a, n)) return 1

// ---- version ----
static int nvse_version(void) {
    const char *e = getenv("FME_NVSE_VERSION");
    return e ? atoi(e) : 6;
}
static int c_version(const FMECall *c, double *r) {
    (void)c;
    *r = nvse_version();
    if (fx->is_console()) fx->console_print("NVSE version: %d", (int)*r);
    return 1;
}
static int c_revision(const FMECall *c, double *r) {
    (void)c;
    *r = nvse_version() ? 4 : 0;
    return 1;
}
static int c_beta(const FMECall *c, double *r) {
    (void)c;
    *r = nvse_version() ? 9 : 0;
    return 1;
}
static int c_zero(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}

// ---- math (degrees where the name starts with d) ----
static double num(const FMEArg *a) {
    return a->type == FME_PARAM_FLOAT ? a->f : (double)(int32_t)a->u;
}
#define MATH1(fn, expr)                                                                                                \
    static int fn(const FMECall *c, double *r) {                                                                       \
        ARGS(1);                                                                                                       \
        double x = num(&a[0]);                                                                                         \
        *r = (expr);                                                                                                   \
        return 1;                                                                                                      \
    }
#define MATH2(fn, expr)                                                                                                \
    static int fn(const FMECall *c, double *r) {                                                                       \
        ARGS(2);                                                                                                       \
        double x = num(&a[0]), y = num(&a[1]);                                                                         \
        *r = (expr);                                                                                                   \
        return 1;                                                                                                      \
    }
#define D2R (M_PI / 180.0)
MATH1(c_exp, exp(x))
MATH1(c_log10, log10(x))
MATH1(c_floor, floor(x))
MATH1(c_ceil, ceil(x))
MATH1(c_sinh, sinh(x)) MATH1(c_cosh, cosh(x)) MATH1(c_tanh, tanh(x)) MATH1(c_dsin, sin(x *D2R))
    MATH1(c_dcos, cos(x *D2R)) MATH1(c_dtan, tan(x *D2R)) MATH1(c_dasin, asin(x) / D2R) MATH1(c_dacos, acos(x) / D2R)
        MATH1(c_datan, atan(x) / D2R) MATH1(c_dsinh, sinh(x *D2R)) MATH1(c_dcosh, cosh(x *D2R))
            MATH1(c_dtanh, tanh(x *D2R)) MATH2(c_pow, pow(x, y)) MATH2(c_fmod, y != 0 ? x - y * floor(x / y) : 0)
                MATH2(c_atan2, atan2(x, y))
                    MATH2(c_datan2, atan2(x, y) / D2R) static int c_rand(const FMECall *c, double *r) {
    ARGS(2);
    double lo = num(&a[0]), hi = num(&a[1]);
    *r = lo + (hi - lo) * (arc4random() / 4294967296.0);
    return 1;
}

// ---- bits (32-bit unsigned) ----
#define BITS2(fn, expr)                                                                                                \
    static int fn(const FMECall *c, double *r) {                                                                       \
        ARGS(2);                                                                                                       \
        uint32_t x = (uint32_t)(int64_t)num(&a[0]), y = (uint32_t)(int64_t)num(&a[1]);                                 \
        *r = (double)(uint32_t)(expr);                                                                                 \
        return 1;                                                                                                      \
    }
BITS2(c_lshift, y < 32 ? x << y : 0)
BITS2(c_rshift, y < 32 ? x >> y : 0)
BITS2(c_and, x &y)
BITS2(c_or, x | y)
BITS2(c_xor, x ^ y) BITS2(c_clearbit, y < 32 ? x & ~(1u << y) : x)
    BITS2(c_setbit, y < 32 ? x | (1u << y) : x) static int c_not(const FMECall *c, double *r) {
    ARGS(1);
    *r = (double)(uint32_t)~(uint32_t)(int64_t)num(&a[0]);
    return 1;
}
static int c_getbit(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t x = (uint32_t)(int64_t)num(&a[0]), y = (uint32_t)(int64_t)num(&a[1]);
    *r = y < 32 ? (x >> y) & 1 : 0;
    return 1;
}

// ---- keyboard (DirectInput scan codes) ----
// a key as NVSE's input commands ask for it: flags 1 (the default) what the game sees, including keys scripts hold or
// tap and leaving out disabled ones; 2 the user's own; 4 only the scripts' (fnv_input_state). The autorun's
// @keydown keys count as the user's.
int fnv_input_state(int key, int flags);
int fnv_input_disabled(int key);
int fme_key_state(int k, int flags) {
    if (!flags) flags = 1;
    if (fnv_input_state(k, flags)) return 1;
    if (k > 0 && k < 256 && fme_key_down(k)) {
        if (flags & 2) return 1;
        if ((flags & 1) && (!fnv_input_disabled(k) || (flags & 0x18))) return 1;
    }
    return 0;
}
static int flags_arg(const FMEArg *a) {
    return a->type == FME_PARAM_ABSENT ? 1 : (int)num(a);
}
static int c_iskeypressed(const FMECall *c, double *r) {
    ARGS(2);
    *r = fme_key_state((int)num(&a[0]), flags_arg(&a[1]));
    return 1;
}
static int c_numkeys(const FMECall *c, double *r) {
    ARGS(1);
    int f = flags_arg(&a[0]), n = 0;
    for (int k = 1; k < 256; k++)
        n += fme_key_state(k, f);
    *r = n;
    return 1;
}
static int c_getkeypress(const FMECall *c, double *r) {   // the nth key held down, -1 if fewer
    ARGS(2);
    int want = (int)num(&a[0]), f = flags_arg(&a[1]);
    *r = -1;
    for (int k = 1; k < 256; k++)
        if (fme_key_state(k, f) && want-- == 0) {
            *r = k;
            break;
        }
    return 1;
}

// ---- forms ----
static uint32_t form_or_self(const FMECall *c, const FMEArg *a) {
    return a->u ? a->u : c->this_obj;
}
int fme_invref_count(uint32_t ref);   // an inventory reference counts as its item, also when passed as the argument
static int c_gettype(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t f = form_or_self(c, &a[0]);
    if (f && is_ref(f) && (!a[0].u || fme_invref_count(f) >= 0)) f = REF_BASE(f);
    *r = f ? FORM_TYPE(f) : 0;
    return 1;
}
static int c_isreference(const FMECall *c, double *r) {
    ARGS(1);
    *r = is_ref(a[0].u);
    return 1;
}
static int c_isformvalid(const FMECall *c, double *r) {
    ARGS(1);
    *r = a[0].u != 0;
    return 1;
}
static int c_getbaseobject(const FMECall *c, double *r) {
    ret_form(r, is_ref(c->this_obj) ? REF_BASE(c->this_obj) : 0);
    return 1;
}
static int c_getbaseform(const FMECall *c, double *r) {
    ret_form(r, is_ref(c->this_obj) ? REF_BASE(c->this_obj) : 0);
    return 1;
}

// ---- form lists (BGSListForm: a BSSimpleList of forms at +0x18, item then next) ----
static int list_each(uint32_t list, int (*f)(uint32_t form, int i, void *ctx), void *ctx) {
    if (!list || FORM_TYPE(list) != FT_FLST) return -1;
    int i = 0;
    for (uint32_t node = list + 0x18; node; node = rds32(node + 4)) {
        uint32_t item = rds32(node);
        if (!item) continue;
        if (f(item, i++, ctx)) return i - 1;
    }
    return -1 - i;
}
static int count_cb(uint32_t f, int i, void *x) {
    (void)f;
    (void)i;
    (void)x;
    return 0;
}
static int nth_cb(uint32_t f, int i, void *x) {
    uint32_t *p = x;
    if ((uint32_t)i == p[0]) {
        p[1] = f;
        return 1;
    }
    return 0;
}
static int find_cb(uint32_t f, int i, void *x) {
    (void)i;
    return f == *(uint32_t *)x;
}
static int c_listcount(const FMECall *c, double *r) {
    ARGS(1);
    int n = list_each(a[0].u, count_cb, NULL);
    *r = n < -1 ? -1 - n : 0;
    if (fx->is_console()) fx->console_print("ListGetCount >> %g", *r);
    return 1;
}
static int c_listnth(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t p[2] = {(uint32_t)(int64_t)num(&a[1]), 0};
    list_each(a[0].u, nth_cb, p);
    ret_form(r, p[1]);
    if (fx->is_console()) fx->console_print("ListGetNthForm >> %08X", p[1] ? FORM_ID(p[1]) : 0);
    return 1;
}
static int c_listindex(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t f = a[1].u;
    int i = list_each(a[0].u, find_cb, &f);
    *r = i >= 0 ? i : -1;
    if (fx->is_console()) fx->console_print("ListGetFormIndex >> %g", *r);
    return 1;
}

// ---- console and debug ----
static int debug_mode;
static void format_to(char *out, size_t n, const FMEArg *a,
                      int na) {   // NVSE-style: %g %f %.2f %e, %r newline, %% percent
    const char *f = a[0].s;
    size_t o = 0;
    int k = 1;
    while (*f && o + 1 < n) {
        if (*f != '%') {
            out[o++] = *f++;
            continue;
        }
        f++;
        if (*f == '%') {
            out[o++] = '%';
            f++;
            continue;
        }
        if (*f == 'r' || *f == 'R') {
            out[o++] = '\n';
            f++;
            continue;
        }
        char spec[16] = "%";
        int s = 1;
        while (*f && strchr("0123456789.-+ #", *f) && s < 12)
            spec[s++] = *f++;
        char conv = *f ? *f++ : 'g';
        if (!strchr("gGfFeE", conv)) conv = 'g';
        spec[s++] = conv;
        spec[s] = 0;
        double v = k < na ? num(&a[k++]) : 0;
        o += snprintf(out + o, n - o, spec, v);
        if (o >= n) o = n - 1;
    }
    out[o] = 0;
}
static int c_printtoconsole(const FMECall *c, double *r) {
    (void)r;
    FMEArg a[21];
    if (!fx->extract_args(c, a, 21)) return 1;
    char b[1024];
    format_to(b, sizeof b, a, 21);
    fx->console_print("%s", b);
    return 1;
}
static int c_debugprint(const FMECall *c, double *r) {
    if (!debug_mode) return 1;
    return c_printtoconsole(c, r);
}
static int c_setdebugmode(const FMECall *c, double *r) {
    (void)r;
    ARGS(1);
    debug_mode = (int)num(&a[0]) != 0;
    return 1;
}
static int c_getdebugmode(const FMECall *c, double *r) {
    (void)c;
    *r = debug_mode;
    return 1;
}

// ---- inert: logged once ----
static uint8_t warned[0x8000 / 8];
static uint32_t miss_count[0x8000];
static uint8_t miss_mod[0x8000];
static void write_missing(void);
static int c_stub(const FMECall *c, double *r) {
    *r = 0;
    uint16_t op = c->opcode;
    if (op >= 0x8000) return 1;
    if (!miss_count[op]++) {
        miss_mod[op] = c->script ? (uint8_t)(rds32(c->script + 0xc) >> 24) : 255;
        const char *owner = "NVSE", *nm = fme_registry_name(op, &owner);
        fx->log("%s command %s (0x%04x) isn't implemented yet: returns 0", owner, nm ? nm : "?", op);
        write_missing();
    }
    return 1;
}
// DecompileScript: left out on purpose (it needs a decompiler for compiled scripts). A script that calls it gets
// nothing, so every call says so in the log, the console and the corner of the screen, and the first one of a session
// in a message box as well. Still counted as missing in the compatibility report.
static int c_decompile_refused(const FMECall *c, double *r) {
    void fme_message_box(const char *text);
    void fme_corner_message_ex(const char *text, const char *icon, const char *sound, float secs);
    char who[64] = "the console", msg[400];
    if (c->script) snprintf(who, sizeof who, "script %08X", rds32(c->script + 0xc));
    snprintf(msg, sizeof msg, "DecompileScript is NOT SUPPORTED by this port: no file was written (called by %s).",
             who);
    fx->log("ERROR: %s", msg);
    fx->console_print("ERROR: %s", msg);
    fme_corner_message_ex(msg, NULL, NULL, 8.0f);
    static int boxed;
    if (!boxed++) fme_message_box(msg);
    return c_stub(c, r);
}
static int c_plugin_stub(const FMECall *c, double *r) {
    return c_stub(c, r);
}

static const struct {
    const char *name;
    FMEExecute fn;
} impl[] = {
    {"GetNVSEVersion", c_version},
    {"GetNVSERevision", c_revision},
    {"GetNVSEBeta", c_beta},
    {"Exp", c_exp},
    {"Log10", c_log10},
    {"Floor", c_floor},
    {"Ceil", c_ceil},
    {"Pow", c_pow},
    {"Fmod", c_fmod},
    {"Rand", c_rand},
    {"ATan2", c_atan2},
    {"Sinh", c_sinh},
    {"Cosh", c_cosh},
    {"Tanh", c_tanh},
    {"dSin", c_dsin},
    {"dCos", c_dcos},
    {"dTan", c_dtan},
    {"dASin", c_dasin},
    {"dACos", c_dacos},
    {"dATan", c_datan},
    {"dATan2", c_datan2},
    {"dSinh", c_dsinh},
    {"dCosh", c_dcosh},
    {"dTanh", c_dtanh},
    {"LeftShift", c_lshift},
    {"RightShift", c_rshift},
    {"LogicalAnd", c_and},
    {"LogicalOr", c_or},
    {"LogicalXor", c_xor},
    {"LogicalNot", c_not},
    {"ClearBit", c_clearbit},
    {"SetBit", c_setbit},
    {"GetBit", c_getbit},
    {"IsKeyPressed", c_iskeypressed},
    {"GetNumKeysPressed", c_numkeys},
    {"GetKeyPress", c_getkeypress},
    {"GetType", c_gettype},
    {"IsReference", c_isreference},
    {"IsFormValid", c_isformvalid},
    {"GetBaseObject", c_getbaseobject},
    {"GetBaseForm", c_getbaseform},
    {"ListGetCount", c_listcount},
    {"ListGetNthForm", c_listnth},
    {"ListGetFormIndex", c_listindex},
    {"PrintToConsole", c_printtoconsole},
    {"DebugPrint", c_debugprint},
    {"SetDebugMode", c_setdebugmode},
    {"GetDebugMode", c_getdebugmode},
};

static FMEExecute impl_lookup(const char *name) {
    for (size_t k = 0; k < sizeof impl / sizeof impl[0]; k++)
        if (!strcmp(impl[k].name, name)) return impl[k].fn;
    return NULL;
}
int fme_knvse_is_expr(uint16_t op);   // fme_knvse.c
static uint8_t plugin_expr[UINT16_MAX + 1];
int fme_nvse_kind(uint16_t op) {
    for (int i = 0; i < NVSE_NCMDS; i++)
        if (nvse_cmds[i].op == op) return nvse_cmds[i].kind;
    if (plugin_expr[op]) return 1;
    return fme_knvse_is_expr(op) ? 1 : 0;   // a plugin command whose arguments are expressions
}
int fme_nvse_kind_of(const char *name) {
    for (int i = 0; i < NVSE_NCMDS; i++)
        if (!strcasecmp(nvse_cmds[i].name, name) || (nvse_cmds[i].alias[0] && !strcasecmp(nvse_cmds[i].alias, name)))
            return nvse_cmds[i].kind;
    return -1;
}
int nvse_param_count(uint16_t op) {
    for (int i = 0; i < NVSE_NCMDS; i++)
        if (nvse_cmds[i].op == op) return nvse_cmds[i].kind == 0 ? nvse_cmds[i].np : 0;
    return 0;
}
FMEExecute nvse_forms_lookup(const char *name, uint16_t op);   // fme_nvse_forms.c
FMEExecute nvse_game_lookup(const char *name);                 // fme_nvse_game.c
FMEExecute nvse_refs_lookup(const char *name);                 // fme_nvse_refs.c
FMEExecute nvse_math_lookup(const char *name);                 // fme_nvse_math.c
FMEExecute nvse_script_lookup(const char *name);               // fme_nvse_script.c
FMEExecute nvse_controls_lookup(const char *name);             // fme_nvse_controls.c
FMEExecute nvse_input_lookup(const char *name);                // fme_nvse_input.c
FMEExecute nvse_strings_lookup(const char *name);              // fme_nvse_strings.c
FMEExecute nvse_ui_lookup(const char *name);                   // fme_nvse_ui.c
FMEExecute nvse_arrays_lookup(const char *name);               // fme_nvse_arrays.c

// the native implementation of an NVSE command, if any (also the mod manager's "is it available" test)
FMEExecute nvse_expr_lookup(const char *name);   // fme_expr.c
int fme_plugin_ret_type(uint16_t op);            // fme_jip.c
int fme_nvse_ret_type(uint16_t op) {
    for (int i = 0; i < NVSE_NCMDS; i++)
        if (nvse_cmds[i].op == op) return nvse_cmds[i].ret;
    return fme_plugin_ret_type(op);
}
FMEExecute nvse_native_lookup(const char *name, uint16_t op, int kind) {
    if (kind != 0)
        return nvse_expr_lookup(name);   // compiled by NVSE's expression compiler: the script language engine
    FMEExecute fn = nvse_input_lookup(name);
    if (!fn) fn = nvse_strings_lookup(name);
    if (!fn) fn = nvse_ui_lookup(name);
    if (!fn) fn = nvse_arrays_lookup(name);
    if (!fn) fn = impl_lookup(name);
    if (!fn) fn = nvse_forms_lookup(name, op);
    if (!fn) fn = nvse_game_lookup(name);
    if (!fn) fn = nvse_refs_lookup(name);
    if (!fn) fn = nvse_math_lookup(name);
    if (!fn) fn = nvse_script_lookup(name);
    if (!fn) fn = nvse_controls_lookup(name);
    if (!fn)
        fn = nvse_expr_lookup(
            name);   // plain-parameter commands that live with the script engine (GetUserTime, the _OLD calls)
    return fn;
}

// ---- commands called but not implemented: counted, and written to fme_missing.tsv for the mod manager ----
static void write_missing(void) {
    char p[1300];
    snprintf(p, sizeof p, "%s/fme_missing.tsv", rt_data_dir);
    FILE *f = fopen(p, "w");
    if (!f) return;
    uint32_t dh = rds32(0x011c3f2cu);
    for (unsigned op = 0; op < 0x8000; op++)
        if (miss_count[op]) {
            const char *owner = "?", *name = fme_registry_name((uint16_t)op, &owner);
            uint32_t file = dh && miss_mod[op] < 255 ? rds32(dh + 0x21c + 4u * miss_mod[op]) : 0;
            fprintf(f, "%04x\t%s\t%s\t%u\t%s\n", op, name && *name ? name : "(unnamed)", owner, miss_count[op],
                    file ? (const char *)gp(file + 0x20) : "(console)");
        }
    fclose(f);
}
static void reset_missing(void) {
    char p[1300];
    snprintf(p, sizeof p, "%s/fme_missing.tsv", rt_data_dir);
    remove(p);
}
static int c_plugin_stub(const FMECall *c, double *r);
// Known signatures let scripts compile conditional effects even without a
// secondary renderer. Calls still use the missing-command reporter, and
// availability checks must not count these as native implementations.
static const struct { const char *name; const char *params; } optional_effects[] = {
    {"AttachExtraCamera", "00018081"},
    {"ProjectExtraCamera", "000002818181"},
};
const char *fme_optional_signature(const char *name) {
    for (size_t i = 0; i < sizeof optional_effects / sizeof *optional_effects; i++)
        if (!strcasecmp(name, optional_effects[i].name)) return optional_effects[i].params;
    return NULL;
}
static int plugin_native;
static void add_plugin_stub(uint16_t op, const char *name, const char *owner) {
    (void)owner;
    FMECommand cmd = {name, "", "", 0, 0, NULL, c_plugin_stub, op};
    FMEParam p[22];
    int fme_plugin_impl(const char *, uint16_t, FMECommand *, FMEParam *);
    int impl = fme_plugin_impl(name, op, &cmd, p);
    if (impl) plugin_native++;
    const char *sig = impl ? NULL : fme_optional_signature(name);
    if (sig) {
        cmd.params = p;
        for (; *sig; sig += 2) {
            unsigned b;
            sscanf(sig,"%2x",&b);
            p[cmd.nparams++] = (FMEParam){"", b & 127, !!(b & 128)};
        }
    }
    if (!impl && !sig) {   // not written yet: a source script using it is refused (the compiler calls a parser only when there are parameters)
        static FMEParam any = {"", 0, 1};
        cmd.nparams = 1;
        cmd.params = &any;
        if (fx->register_command(&cmd)) {
            uint32_t fme_unknown_parser(uint16_t op);
            wrs32(0x21000000u + 40u * (uint32_t)(op - 0x1000) + 0x1c, fme_unknown_parser(op));
        }
        return;
    }
    if (!fx->register_command(&cmd)) return;
    uint32_t e = 0x21000000u + 40u * (uint32_t)(op - 0x1000);
    uint32_t fme_jip_condition(FMEExecute, const char *);
    uint32_t condition = fme_jip_condition(cmd.execute, name);
    if (condition) {
        wrs32(e + 0x20, condition);
        wrs32(e + 0x24, 1);
    }
    if (impl == 2) {   // its arguments are NVSE expressions (a plugin's Cmd_Expression_Plugin_Parse)
        plugin_expr[op] = 1;
        uint32_t fme_expr_parser(uint16_t op);
        wrs32(e + 0x1c, fme_expr_parser(op));
        uint32_t p1 = gcalloc(1, 12);   // one parameter, so the game's compiler hands it its arguments
        wrs32(p1, gstrdup("expression"));
        wrs32(p1 + 4, 0);
        wrs32(p1 + 8, 1);
        wrs16(e + 0x12, 1);
        wrs32(e + 0x14, p1);
    } else if (cmd.nparams > 0) {
        uint32_t fme_args_parser(uint16_t op);
        wrs32(e + 0x1c, fme_args_parser(op));
    }
}

void fme_nvse_init(void) {
    fx = fme_api();
    int n = 0, native = 0, inert = 0, cons = 0;
    for (int i = 0; i < NVSE_NCMDS; i++) {
        const typeof(nvse_cmds[0]) *d = &nvse_cmds[i];
        if (d->kind == 2) {
            cons += fme_import_console(d->op, d->name);
            continue;
        }
        {   // a few of NVSE's own are written in fme_jip.c, with their parameters
            int fme_plugin_impl(const char *, uint16_t, FMECommand *, FMEParam *);
            FMEParam pp[22];
            FMECommand pc = {d->name, d->alias, "", d->ref, 0, NULL, NULL, d->op};
            if (d->kind == 0 && fme_plugin_impl(d->name, d->op, &pc, pp)) {
                if (fx->register_command(&pc)) {
                    n++;
                    native++;
                    if (pc.nparams > 0) {
                        uint32_t fme_args_parser(uint16_t op);
                        wrs32(0x21000000u + 40u * (uint32_t)(d->op - 0x1000) + 0x1c, fme_args_parser(d->op));
                    }
                }
                continue;
            }
        }
        FMEExecute fn = nvse_native_lookup(d->name, d->op, d->kind);
        FMEParam p[26];
        int np = d->kind == 0 ? d->np : 0;   // other parsers: phase 3 (NVSE's expression compiler)
        for (int k = 0; k < np; k++)
            p[k] = (FMEParam){"", d->p[k] & 0x7f, (d->p[k] & 0x80) != 0};
        FMEExecute run = fn ? fn : !strcmp(d->name, "DecompileScript") ? c_decompile_refused : c_stub;
        FMECommand cmd = {d->name, d->alias, "", d->ref, np, p, run, d->op};
        if (fx->register_command(&cmd)) {
            if (d->op == 0x15c3) { // GetPerkRank also appears in perk entry conditions.
                uint32_t fme_jip_condition(FMEExecute, const char *);
                uint32_t entry = 0x21000000u + 40u * (d->op - 0x1000);
                wrs32(entry + 0x20, fme_jip_condition(run, d->name));
                wrs32(entry + 0x24, 1);
            }
            n++;
            if (fn)
                native++;
            else {
                inert++;
                if (getenv("FME_LIST_INERT")) fx->log("inert NVSE command: %s", d->name);
            }
            static const char *own[] = {"Let",      "while", "loop", "ForEach", "ForEachAlt",
                                        "continue", "break", "Call", "testexpr"};   // kind 3 ones it parses
            int mine = d->kind == 1;
            for (size_t k = 0; k < sizeof own / sizeof own[0]; k++)
                if (!strcmp(d->name, own[k])) mine = 1;
            if (mine) {
                uint32_t fme_expr_parser(uint16_t op), e = 0x21000000u + 40u * (uint32_t)(d -> op - 0x1000);
                wrs32(e + 0x1c, fme_expr_parser(d->op));
                // one string parameter (eval, Ternary...): the game's if / set compiler hands a command its arguments
                // only when it has parameters; the translator puts an NVSE expression there as a string
                uint32_t p1 = gcalloc(1, 12);
                wrs32(p1, gstrdup("expression"));
                wrs32(p1 + 4, 0);
                wrs32(p1 + 8, 1);
                wrs16(e + 0x12, 1);
                wrs32(e + 0x14, p1);
            } else if (d->kind == 0 && np > 0) {   // its arguments may be expressions in source scripts (fme_compile.c)
                uint32_t fme_args_parser(uint16_t op);
                wrs32(0x21000000u + 40u * (uint32_t)(d->op - 0x1000) + 0x1c, fme_args_parser(d->op));
            }
        }
    }
    reset_missing();
    atexit(write_missing);
    fme_registry_each_plugin(add_plugin_stub);   // the known extender plugins' commands: stubs that report their use
    fx->log(
        "NVSE commands: %d at NVSE's opcodes (%d native, %d inert, %d console imports); %d plugin commands native; GetNVSEVersion reports %d",
        n + cons, native, inert, cons, plugin_native, nvse_version());
}
