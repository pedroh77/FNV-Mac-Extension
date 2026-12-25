// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// FME's script language engine: runs NVSE's compiled expressions (Let, eval, while/loop, array and string
// expressions), the form mods ship their scripts in. An expression command's arguments are: a count byte, then per
// argument a 16-bit length (its own two bytes included) and tokens in postfix order:
//   B/I/L/Z  number (8/16/32-bit integer, double)      S  string (16-bit length, text)
//   R        form (index into the script's reference list)   G  global variable (reference index)
//   V        variable: type (0 float, 1 integer, 2 string, 3 array, 4 ref), reference index (0: this script's own
//            variables, else the variables of that quest or reference), variable id
//   X / x    command: reference index, opcode, 16-bit length of its arguments (own two bytes included), the arguments
//            in that command's own format; x takes the reference it runs on from the expression (the . operator)
//   below 45 an operator (the numbering of NVSE's operator table)
// The tokens are built into a tree and evaluated, && and || evaluating their right side only when needed.
// Loops move the script runner: fme_script_step (hooks.txt, where ScriptRunner::Run advances to the next line) sets
// the line size so the next line read is the jump target.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <ctype.h>
#include <dirent.h>
#include "rt32.h"
#include "fme.h"
#include "fme_arrays.h"

const FMEInterface *fme_api(void);
int fme_command_entry(uint16_t op, uint32_t *params, uint32_t *exec);   // fme.c
int fme_nvse_ret_type(uint16_t op);                                     // fme_nvse.c
uint32_t fme_str_new(const char *s, uint8_t mod);
const char *fme_str_get(uint32_t id);
void fme_str_set(uint32_t id, const char *s);
void fme_str_free(uint32_t id);
const char *fme_form_name(uint32_t form);
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_GLOB = 6, FT_REFR = 58, FT_LAST_REF = 64, FT_QUST = 71 };
#define FNV_GET_REFOBJ 0x005ac4f0u   // Script::GetReferencedObject(index, locals) (thiscall): +8 the form
#define FNV_REF_LOCALS 0x005673e0u   // TESObjectREFR::GetScriptVariables (thiscall)

enum { T_ERR, T_NUM, T_FORM, T_STR, T_ARR, T_VAR, T_ELEM, T_GLOBAL, T_PAIR, T_SLICE, T_EMPTY };
typedef struct EV {
    int t;
    double n;
    uint32_t form;
    char *s;
    uint32_t arr;
    uint32_t var;
    uint8_t vt;         // T_VAR: the guest variable record, its type
    Val key;            // T_ELEM: arr + key
    struct EV *a, *b;   // T_PAIR
    double n2;          // T_SLICE: n..n2
} EV;
typedef struct {
    const FMECall *c;
    const uint8_t *d;
    uint32_t data;
    uint8_t mod;
    int err;
} Ctx;

static EV ev_num(double n) {
    EV e = {0};
    e.t = T_NUM;
    e.n = n;
    return e;
}
static EV ev_form(uint32_t id) {
    EV e = {0};
    e.t = T_FORM;
    e.form = id;
    return e;
}
static EV ev_str(const char *s) {
    EV e = {0};
    e.t = T_STR;
    e.s = strdup(s ? s : "");
    return e;
}
static EV ev_arr(uint32_t id) {
    EV e = {0};
    e.t = T_ARR;
    e.arr = id;
    return e;
}
static EV ev_err(void) {
    EV e = {0};
    return e;
}
static void ev_free(EV *e) {
    if (e->t == T_STR) free(e->s);
    if (e->t == T_ELEM && e->key.type == V_STR) free(e->key.s);
    if (e->t == T_PAIR) {
        ev_free(e->a);
        ev_free(e->b);
        free(e->a);
        free(e->b);
    }
    e->t = T_ERR;
    e->s = NULL;
}
static int fail_quiet;   // testexpr: errors are the answer, not something to report
static void script_error_event(const char *what);
static void fail(Ctx *x, const char *what) {
    if (!x->err && !fail_quiet) script_error_event(what);
    if (!x->err && !fail_quiet) {
        static int n;
        if (n++ < 40)
            fx->log("script %08X, offset %u: %s", x->c->script ? FORM_ID(x->c->script) : 0,
                    x->c->opcode_offset_ptr ? rds32(x->c->opcode_offset_ptr) : 0, what);
    }
    x->err = 1;
}

// ---- variables ----
static uint32_t find_var(uint32_t locals, uint32_t id) {
    for (uint32_t node = locals ? rds32(locals + 0xc) : 0; node; node = rds32(node + 4)) {
        uint32_t v = rds32(node);
        if (v && rds32(v) == id) return v;
    }
    return 0;
}
uint32_t fme_find_var(uint32_t locals, uint32_t id) {   // fme_script.c
    return find_var(locals, id);
}
static uint32_t ref_form(Ctx *x, uint32_t idx) {   // the script's reference list entry -> form
    // the list read directly (script +0x44: nodes of entry, next; an entry: form +8, variable id +0xc, a reference
    // variable's form being the one its variable holds). The game's own Script::GetReferencedObject keeps a one-entry
    // cache that has handed back stale entries to calls made from here.
    uint32_t s = x->c->script;
    if (!s || !idx || idx > rds32(s + 0x1c)) return 0;
    uint32_t node = s + 0x44;
    for (uint32_t i = 1; i < idx && node; i++)
        node = rds32(node + 4);
    uint32_t e = node ? rds32(node) : 0;
    if (e < 0x10000) return 0;
    uint32_t f = rds32(e + 8), vid = rds32(e + 0xc);
    if (vid && x->c->locals) {
        uint32_t var = find_var(x->c->locals, vid), id = var ? rds32(var + 8) : 0;
        f = id ? fx->lookup_form(id) : 0;
    }
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("FME_REF_CHECK") != NULL;
    if (dbg) {
        uint32_t a[2] = {idx, x->c->locals}, g = fx->call_this(FNV_GET_REFOBJ, s, 2, a),
                 gf = g >= 0x10000 ? rds32(g + 8) : 0;
        static int w;
        if (gf != f && w++ < 20)
            fx->log("script %08X ref %u: list entry %08x form %08x var %u; the game's lookup gave entry %08x form %08x",
                    FORM_ID(s), idx, e, f, vid, g, gf);
    }
    return f >= 0x10000 ? f : 0;
}
static uint32_t locals_of(Ctx *x, uint32_t idx) {
    if (!idx) return x->c->locals;
    uint32_t f = ref_form(x, idx);
    if (!f) return 0;
    if (FORM_TYPE(f) == FT_QUST) return rds32(f + 0x5c);
    if (FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF) return fx->call_this(FNV_REF_LOCALS, f, 0, NULL);
    return 0;
}
static uint32_t var_form_id(uint32_t var) {
    return rds32(var + 8);
}   // a form in a variable: its ID in the value's low half

// what a value is, for use: variables, elements and globals read
static EV rvalue(Ctx *x, EV e) {
    switch (e.t) {
    case T_VAR: {
        double v = rdsd(e.var + 8);
        if (e.vt == 4) return ev_form(var_form_id(e.var));
        if (e.vt == 2) {
            const char *s = fme_str_get((uint32_t)v);
            return ev_str(s ? s : "");
        }
        if (e.vt == 3)
            return ev_arr(fme_arr((uint32_t)v) ? (uint32_t)v
                                               : 0);   // an id that is no array (any more, after a load): null
        return ev_num(v);
    }
    case T_ELEM: {
        Val *v = fme_arr_get(e.arr, &e.key);
        EV r;
        if (!v) {
            fail(x, "array element not found");
            r = ev_err();
        } else
            r = v->type == V_NUM    ? ev_num(v->n)
                : v->type == V_FORM ? ev_form(v->form)
                : v->type == V_STR  ? ev_str(v->s)
                : v->type == V_ARR  ? ev_arr(v->arr)
                                    : ev_err();
        ev_free(&e);
        return r;
    }
    case T_GLOBAL: return ev_num(rdsf(e.form + 0x24));
    default: return e;
    }
}
static int truth(const EV *e) {
    return e->t == T_NUM    ? e->n != 0
           : e->t == T_FORM ? e->form != 0
           : e->t == T_STR  ? e->s[0] != 0
           : e->t == T_ARR  ? e->arr != 0
                            : 0;
}
static double to_num(const EV *e) {
    return e->t == T_NUM    ? e->n
           : e->t == T_FORM ? e->form
           : e->t == T_STR  ? strtod(e->s, NULL)
           : e->t == T_ARR  ? e->arr
                            : 0;
}
static Val to_val(const EV *e) {
    Val v = {0};
    switch (e->t) {
    case T_NUM:
        v.type = V_NUM;
        v.n = e->n;
        break;
    case T_FORM:
        v.type = V_FORM;
        v.form = e->form;
        break;
    case T_STR:
        v.type = V_STR;
        v.s = e->s;
        break;
    case T_ARR:
        v.type = V_ARR;
        v.arr = e->arr;
        break;
    default: break;
    }
    return v;   // borrows e's string
}
static char *to_text(const EV *e) {
    char b[64];
    switch (e->t) {
    case T_STR: return strdup(e->s);
    case T_NUM: snprintf(b, sizeof b, "%g", e->n); return strdup(b);   // as xNVSE: 1e+06 for a million
    case T_FORM: {
        uint32_t f = e->form ? fx->lookup_form(e->form) : 0;
        const char *nm = f ? fme_form_name(f) : "";
        return strdup(*nm ? nm : "<no name>");
    }
    case T_ARR: snprintf(b, sizeof b, "array %u", e->arr); return strdup(b);
    default: return strdup("");
    }
}

// assignment: target a variable, an array element or a global; returns the value assigned
static EV assign(Ctx *x, EV *target, EV v) {
    switch (target->t) {
    case T_VAR:
        if (target->vt == 4) {
            wrs64(target->var + 8, 0);
            wrs32(target->var + 8, v.t == T_FORM ? v.form : (uint32_t)(int64_t)to_num(&v));
            // Script::GetReferencedObject remembers the last entry it resolved (script, index, variables): the form
            // it found for this variable is no longer the one
            uint32_t teb = rt_thread()->teb, slots = teb ? rds32(teb + 0x2c) : 0,
                     blk = slots ? rds32(slots + 4 * rds32(0x0126fd98u)) : 0;
            if (blk) wrs32(blk + 0x288, 0);
            // emptied: the game only replaces the form it keeps for the variable when the new one isn't empty
            if (!rds32(target->var + 8) && x->c->script) {
                uint32_t vid = rds32(target->var), sc = x->c->script, n = rds32(sc + 0x1c), node = sc + 0x44;
                for (uint32_t i = 1; node && i <= n; i++, node = rds32(node + 4)) {
                    uint32_t e = rds32(node);
                    if (e >= 0x10000 && rds32(e + 0xc) == vid) wrs32(e + 8, 0);
                }
            }
        } else if (target->vt == 2) {
            char *s = to_text(&v);
            uint32_t id = (uint32_t)rdsd(target->var + 8);
            if (fme_str_get(id))
                fme_str_set(id, s);
            else
                wrsd(target->var + 8, fme_str_new(s, x->mod));
            free(s);
        } else if (target->vt == 3) {
            uint32_t old_id = (uint32_t)rdsd(target->var + 8);
            uint32_t new_id = v.t == T_ARR ? v.arr : 0;
            if (new_id) fme_arr_retain(new_id);
            wrsd(target->var + 8, new_id);
            if (old_id) fme_arr_release(old_id);
        }
        else
            wrsd(target->var + 8, target->vt == 1 ? floor(to_num(&v)) : to_num(&v));
        break;
    case T_ELEM: {
        Val val = to_val(&v);
        if (!fme_arr_set(target->arr, &target->key, &val)) fail(x, "array element can't be set");
        break;
    }
    case T_GLOBAL: wrsf(target->form + 0x24, (float)to_num(&v)); break;
    default: fail(x, "assignment to something that isn't a variable"); break;
    }
    return v;
}

static struct EV side;
static int side_on, side_want;
static uint32_t lambda_id(Ctx *x, uint32_t data, uint32_t len);
typedef struct { uint32_t data, length; } LambdaCode;
static LambdaCode *lambda_code;
static uint32_t ncode, capacity_code;
uint32_t fme_store_lambda(uint32_t data, uint32_t len) {
    if (ncode == capacity_code) {
        if (ncode >= 65536) return 0;
        uint32_t cap = ncode ? 2*ncode : 64;
        LambdaCode *more = realloc(lambda_code, cap * sizeof *more);
        if (!more) return 0;
        lambda_code = more;
        capacity_code = cap;
    }
    lambda_code[ncode] = (LambdaCode){data, len};
    return ++ncode;
}
// ---- commands inside expressions ----
static int returns_form(uint16_t op) {
    static const uint16_t v[] = {0x1025, 0x10CD, 0x10CE, 0x10CF, 0x10E8, 0x10E9, 0x1113,
                                 0x116B, 0x11BD, 0x11CF, 0x124E, 0x1265, 0x11D1};
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
        if (v[i] == op) return 1;
    return 0;
}
// NVSE lets any argument of a command be an expression: the 16-bit length 0xFFFF, then the expression. The game's
// argument reader (Script::ParseParameters) only knows its own forms, so fme_parse_params (hooks.txt, at its entry)
// rewrites arguments holding one into those and has the reader run on the rewritten copy: numbers as 'z' and a
// double, the 16-bit codes (actor values and the like) as themselves, strings as length and text, and forms through
// reference list entries added to the end of the script's list for the length of the call.
typedef struct {
    uint32_t n0, nodes[8], entries[8];
    int k;
} TempRefs;
static EV eval_at(Ctx *x, uint32_t *off, int want_lvalue);
static int is_ref_param(uint32_t type) {
    return type < 0x50 && rds8(0x0118cdd0u + 8 * type + 5) != 0;
}   // the game's parameter type table: 8 bytes each, +5 "is a form"
int fme_is_ref_param(uint32_t type) {
    return is_ref_param(type);
}
static uint32_t ref_index_for(Ctx *x, uint32_t form, TempRefs *tr) {
    uint32_t s = x->c->script, n = rds32(s + 0x1c), node = s + 0x44, last = node;
    for (uint32_t i = 1; node; i++, node = rds32(node + 4)) {   // already in the list: its index
        uint32_t e = rds32(node);
        last = node;
        if (e >= 0x10000 && !rds32(e + 0xc) && rds32(e + 8) == form && i <= n) return i;
    }
    if (tr->k >= 8) return 0;
    if (!tr->k) tr->n0 = n;
    uint32_t e = gcalloc(1, 16), nd = 0;
    wrs32(e + 8, form);
    if (!rds32(s + 0x44))
        wrs32(s + 0x44, e);
    else {
        nd = gcalloc(1, 8);
        wrs32(nd, e);
        wrs32(last + 4, nd);
    }
    tr->entries[tr->k] = e;
    tr->nodes[tr->k++] = nd;
    wrs32(s + 0x1c, n + 1);
    return n + 1;
}
#define FNV_TLS_INDEX2                                                                                                 \
    0x0126fd98u   // the exe's TLS slot; in its block +0x288: the script of GetReferencedObject's one-entry cache
static void ref_index_done(Ctx *x, TempRefs *tr) {
    if (!tr->k) return;
    uint32_t s = x->c->script;
    for (int i = tr->k - 1; i >= 0; i--) {
        if (!tr->nodes[i])
            wrs32(s + 0x44, 0);
        else {
            for (uint32_t node = s + 0x44; node; node = rds32(node + 4))
                if (rds32(node + 4) == tr->nodes[i]) {
                    wrs32(node + 4, 0);
                    break;
                }
            gfree(tr->nodes[i]);
        }
        gfree(tr->entries[i]);
    }
    wrs32(s + 0x1c, tr->n0);
    tr->k = 0;
    uint32_t teb = rt_thread()->teb, slots = teb ? rds32(teb + 0x2c) : 0,
             blk = slots ? rds32(slots + 4 * rds32(FNV_TLS_INDEX2)) : 0;
    if (blk) wrs32(blk + 0x288, 0);   // the cache may hold an entry that is gone now
}
static int arg_size(Ctx *x, uint32_t params, int i, uint32_t off) {   // bytes of argument i in the game's own form
    uint32_t t = rds32(params + 12 * (uint32_t)i + 4);
    const uint8_t *p = x->d + off;
    uint16_t l;
    if (p[0] == 0xFF && p[1] == 0xFF) {
        memcpy(&l, p + 2, 2);
        return 2 + l;
    }
    if (is_ref_param(t)) return 3;
    switch (t) {
    case 0: memcpy(&l, p, 2); return 2 + l;
    case 1:
    case 2:
    case 23:
        switch (p[0]) {
        case 'n': return 5;
        case 'z': return 9;
        case 'f':
        case 'l':
        case 's': return 3;
        case 'r':
        case 'G':
        case 'Z': return p[0] == 'r' ? 6 : 3;
        default: return -1;
        }
    case 8: return 1;
    case 0x2d:
        return p[0] == 'r'
                   ? 6
                   : 3;   // a script variable: 's' / 'f' + its index (after 'r' + a reference index for another script's)
    default: return 2;
    }
}
static uint32_t form_or_lambda(uint32_t id);
// strings made for one call's arguments: freed a little later (64 calls on)
static uint32_t fme_str_temp(const char *s, uint8_t mod) {
    static uint32_t ring[64];
    static unsigned at;
    void fme_str_free(uint32_t id);
    if (ring[at % 64]) fme_str_free(ring[at % 64]);
    return ring[at++ % 64] = fme_str_new(s, mod);
}
uint32_t fme_var_args[32];   // and the variables given for script-variable parameters
double fme_num_args[32];
uint8_t fme_num_args_set[32];   // and the numbers, at full precision (extract_args reads them back)
uint32_t fme_form_args[32];     // the forms the last expanded call's expression arguments gave, by argument
static uint8_t null_arg[32];    // expression arguments that gave no form, by argument
static uint32_t null_pos[32];
static uint16_t null_idx[32][3];   // where its reference index is in the expanded arguments; the stand-ins' indexes
static uint32_t expand_args(Ctx *x, uint32_t params, uint32_t args_off, TempRefs *added, uint32_t *end) {
    uint16_t raw_n;
    memcpy(&raw_n, x->d + args_off, 2);
    int whole_expr = (raw_n == 0xFFFF);
    int16_t n = whole_expr ? (int16_t)x->d[args_off + 2] : (int16_t)raw_n;
    uint32_t off = args_off + (whole_expr ? 3u : 2u);
    int any = whole_expr;
    uint32_t sizes[32];
    if (n < 0 || n > 32 || !params) return 0;
    for (int i = 0; i < n; i++) {
        int z;
        if (whole_expr) {
            uint16_t l;
            memcpy(&l, x->d + off, 2);
            if (l < 2) return 0;
            z = (int)l;
        } else {
            z = arg_size(x, params, i, off);
            if (z < 0) return 0;
            if (x->d[off] == 0xFF && x->d[off + 1] == 0xFF) any = 1;
        }
        sizes[i] = (uint32_t)z;
        off += (uint32_t)z;
    }
    *end = off;
    if (!any) return 0;
    uint32_t cap = 2 + (off - args_off) + 600u * (uint32_t)n, out = gcalloc(1, cap), o = 2;
    memset(fme_form_args, 0, sizeof fme_form_args);
    memset(fme_num_args_set, 0, sizeof fme_num_args_set);
    memset(null_arg, 0, sizeof null_arg);
    uint8_t *w = gp(out);
    memcpy(w, &n, 2);
    off = args_off + (whole_expr ? 3u : 2u);
    for (int i = 0; i < n; i++) {
        const uint8_t *p = x->d + off;
        uint32_t t = rds32(params + 12 * (uint32_t)i + 4);
        if (!whole_expr && !(p[0] == 0xFF && p[1] == 0xFF)) {
            memcpy(w + o, p, sizes[i]);
            o += sizes[i];
            off += sizes[i];
            continue;
        }
        uint32_t e_off = whole_expr ? off : (off + 2u);
        EV v = eval_at(x, &e_off, t == 0x2d);
        off += sizes[i];   // a script variable parameter wants the variable itself
        if (i < 32) fme_form_args[i] = v.t == T_FORM ? v.form : 0;
        {
            extern int fme_trace_gate;
            if (fme_trace_gate && getenv("FME_TRACE_VAR"))
                fx->log("trace: expression argument %d: type %d form %08X num %g err %d (param type %u)", i, v.t,
                        v.t == T_FORM ? v.form : 0, v.t == T_NUM ? v.n : 0, x->err, t);
        }
        if (x->err) {
            ev_free(&v);
            gfree(out);
            return 0;
        }
        if (is_ref_param(t)) {
            uint32_t f = v.t == T_FORM && v.form
                             ? form_or_lambda(v.form)
                             : 0;   // a lambda is its script object (not a form the game can look up)
            // no form: the game's reader refuses that (and the script stops), where NVSE hands the command a null.
            // Read a stand-in instead (the player, the player's base, bottle caps: whichever the parameter's type
            // accepts); fme_parse_params then puts null in the argument's place.
            uint16_t idx;
            if (!f && i < 32) {
                static const uint32_t stand_in[3] = {0x14, 0x7, 0xF};
                null_arg[i] = 1;
                null_pos[i] = o + 1;
                for (int k = 0; k < 3; k++) {
                    uint32_t sf = fx->lookup_form(stand_in[k]);
                    null_idx[i][k] = sf ? (uint16_t)ref_index_for(x, sf, added) : 0;
                }
                idx = null_idx[i][0];
            } else
                idx = f ? (uint16_t)ref_index_for(x, f, added) : 0;
            w[o++] = 'r';
            memcpy(w + o, &idx, 2);
            o += 2;
        } else if (t == 0) {
            char *s = to_text(&v);
            uint16_t l = (uint16_t)strnlen(s, 512);
            memcpy(w + o, &l, 2);
            memcpy(w + o + 2, s, l);
            o += 2u + l;
            free(s);
        } else if (t == 1 || t == 2 || t == 23) {
            double d = to_num(&v);
            // text for a float argument after a string one (a format string's %z): a string of its own, by id
            if (v.t == T_STR && t == 2 && i > 0 && rds32(params + 4) == 0) d = fme_str_temp(v.s, x->mod);
            w[o++] = 'z';
            memcpy(w + o, &d, 8);
            o += 8;
            if (i < 32) {
                fme_num_args[i] = d;
                fme_num_args_set[i] = 1;
            }
        } else if (t ==
                   0x2d) {   // the variable, as the game's compiler writes one: 'f' (or 's' for an integer) + index
            uint16_t vid = v.t == T_VAR && v.var ? (uint16_t)rds32(v.var) : 0;
            if (i < 32) fme_var_args[i] = v.t == T_VAR ? v.var : 0;
            w[o++] = v.t == T_VAR && v.vt == 1 ? 's' : 'f';
            memcpy(w + o, &vid, 2);
            o += 2;
        } else if (t == 8) {
            char *s = to_text(&v);
            w[o++] = (uint8_t)(s[0] ? s[0] : (int)to_num(&v));
            free(s);
        } else {
            int16_t k = (int16_t)to_num(&v);
            memcpy(w + o, &k, 2);
            o += 2;
        }
        // an empty form as the last argument, where that argument may be left out: left out (the command then
        // answers for the calling reference, as GetFormIDString does on Windows)
        if (i == n - 1 && is_ref_param(t) && !(v.t == T_FORM && v.form) && rds32(params + 12 * (uint32_t)i + 8)) {
            o -= 3;
            int16_t n2 = (int16_t)(n - 1);
            memcpy(w, &n2, 2);
        }
        ev_free(&v);
    }
    return out;
}
static EV run_command(Ctx *x, uint16_t op, uint32_t args_off, uint32_t this_obj) {
    uint32_t params = 0, exec = 0;
    if (!fme_command_entry(op, &params, &exec) || !exec) {
        fail(x, "unknown command in an expression");
        return ev_err();
    }
    uint32_t scratch = gcalloc(1, 16);
    wrs32(scratch + 8, args_off);
    uint32_t a[8] = {params,       x->c->script_data, this_obj, x->c->containing_obj,
                     x->c->script, x->c->locals,      scratch,  scratch + 8};
    side_on = 0;
    side_want = 1;
    fx->call(exec, 8, a);
    side_want = 0;
    if (side_on) {
        side_on = 0;
        gfree(scratch);
        return side;
    }
    double r = rdsd(scratch);
    uint32_t id = rds32(scratch);
    gfree(scratch);
    int rt = op >= 0x1400 ? fme_nvse_ret_type(op) : returns_form(op);
    if (rt == 1) return ev_form(id);
    if (rt == 2) {
        uint32_t sid = (uint32_t)r;
        const char *s = fme_str_get(sid);
        EV e = ev_str(s ? s : "");
        if (sid) fme_str_free(sid);   // the command returned a fresh store ID; the expression owns only its copy
        return e;
    }
    if (rt == 3) return ev_arr((uint32_t)r);
    return ev_num(r);
}

// ---- the tree ----
typedef struct {
    uint8_t kind;
    uint8_t op;
    uint16_t a, b;
    uint32_t off;
} Node;   // kind: the token letter, or 'O' operator
#define MAXN 512
static int arity(uint8_t op) {
    return op == 20 || op == 21 || op == 27 || op == 33 || op == 34 || op == 37 || op == 44 ? 1 : 2;
}
static int build(Ctx *x, uint32_t off, uint32_t end, Node *nd) {   // returns the root's index, -1 on error
    uint16_t stack[MAXN];
    int sp = 0, n = 0;
    const uint8_t *d = x->d;
    while (off < end) {
        if (n >= MAXN - 1) return -1;
        uint8_t t = d[off];
        Node *k = &nd[n];
        k->kind = t;
        k->off = off + 1;
        k->a = k->b = 0xffff;
        k->op = 0;
        switch (t) {
        case 'B':
        case 'b': off += 2; break;
        case 'I':
        case 'i':
        case 'R':
        case 'G': off += 3; break;
        case 'f':   // out-of-line lambda compiled from source
        case 'L':
        case 'l': off += 5; break;
        case 'Z': off += 9; break;
        case 'S': {
            uint16_t l;
            memcpy(&l, d + off + 1, 2);
            off += 3u + l;
            break;
        }
        case 'V': off += 6; break;
        case 'K': off += 1; break;
        case 'X':
        case 'x': {
            uint16_t l;
            memcpy(&l, d + off + 5, 2);
            off += 5u + l;
            break;
        }
        case 'F': {
            uint32_t l;
            memcpy(&l, d + off + 1, 4);
            off += 5u + l;
            break;
        }
        default:
            if (t >= 45) return -1;
            k->kind = 'O';
            k->op = t;
            off += 1;
            if (arity(t) == 2) {
                if (sp < 2) return -1;
                k->b = stack[--sp];
                k->a = stack[--sp];
            } else {
                if (sp < 1) return -1;
                k->a = stack[--sp];
            }
            break;
        }
        stack[sp++] = (uint16_t)n++;
    }
    return sp == 1 ? stack[0] : -1;
}

static EV eval(Ctx *x, Node *nd, int i);
static EV eval_r(Ctx *x, Node *nd, int i) {
    return rvalue(x, eval(x, nd, i));
}
static EV subscript(Ctx *x, EV base, EV key) {
    EV b = rvalue(x, base), r = ev_err();
    if (b.t == T_ARR && key.t == T_SLICE) {   // a[lo:hi]: a new array of those elements (negative: from the end)
        Arr *ar = fme_arr(b.arr);
        long n = ar ? (long)ar->n : 0, lo = (long)key.n, hi = (long)key.n2;
        if (lo < 0) lo += n;
        if (hi < 0) hi += n;
        if (lo < 0) lo = 0;
        if (hi >= n) hi = n - 1;
        uint32_t id = fme_arr_new(ARR_ARRAY, x->mod);
        for (long i = lo; ar && ar->kind == ARR_ARRAY && i <= hi; i++) {
            Val v = fme_arr(b.arr)->el[i].v;
            fme_arr_push(id, &v);
        }
        r = ev_arr(id);
    } else if (b.t == T_ARR && (key.t == T_NUM || key.t == T_STR)) {
        r.t = T_ELEM;
        r.arr = b.arr;
        r.key.type = key.t == T_NUM ? V_NUM : V_STR;
        if (key.t == T_NUM) {
            Arr *ar = fme_arr(b.arr);
            r.key.n = key.n < 0 && ar && ar->kind == ARR_ARRAY ? key.n + ar->n : key.n;
        } else
            r.key.s = strdup(key.s);
    } else if (b.t == T_STR && key.t == T_NUM) {
        size_t l = strlen(b.s);
        char c[2] = {key.n >= 0 && (size_t)key.n < l ? b.s[(size_t)key.n] : 0, 0};
        r = ev_str(c);
    } else if (b.t == T_STR && key.t == T_SLICE) {
        long l = (long)strlen(b.s), lo = (long)key.n, hi = (long)key.n2;
        if (lo < 0) lo += l;
        if (hi < 0) hi += l;
        if (lo < 0) lo = 0;
        if (hi >= l) hi = l - 1;
        char *s = hi >= lo ? strndup(b.s + lo, (size_t)(hi - lo + 1)) : strdup("");
        r = ev_str(s);
        free(s);
    } else
        fail(x, "[] on something that isn't an array or a string");
    ev_free(&b);
    ev_free(&key);
    return r;
}
static int val_equal(const Val *a, const Val *b);
static int
arr_equal(uint32_t ia,
          uint32_t ib) {   // the same array, or the same keys and values (arrays inside compared the same way)
    if (ia == ib) return 1;
    Arr *a = fme_arr(ia), *b = fme_arr(ib);
    if (!a || !b || a->kind != b->kind || a->n != b->n) return 0;
    for (uint32_t i = 0; i < a->n; i++)
        if (!val_equal(&a->el[i].key, &b->el[i].key) || !val_equal(&a->el[i].v, &b->el[i].v)) return 0;
    return 1;
}
static int val_equal(const Val *a, const Val *b) {
    if (a->type != b->type) return 0;
    return a->type == V_NUM    ? a->n == b->n
           : a->type == V_FORM ? a->form == b->form
           : a->type == V_STR  ? !strcasecmp(a->s, b->s)
           : a->type == V_ARR  ? arr_equal(a->arr, b->arr)
                               : 1;
}
static EV binary(Ctx *x, uint8_t op, EV l, EV r) {
    EV out = ev_err();
    switch (op) {
    case 4:
    case 5: {   // == !=
        int eq = l.t == T_ARR && r.t == T_ARR     ? arr_equal(l.arr, r.arr)
                 : l.t == T_STR || r.t == T_STR   ? (l.t == r.t && !strcasecmp(l.s, r.s))
                 : l.t == T_FORM || r.t == T_FORM ? (uint32_t)(int64_t)to_num(&l) == (uint32_t)(int64_t)to_num(&r)
                                                  : to_num(&l) == to_num(&r);
        out = ev_num(op == 4 ? eq : !eq);
        break;
    }
    case 6:
    case 7:
    case 8:
    case 9: {
        double c = l.t == T_STR && r.t == T_STR ? strcasecmp(l.s, r.s) : to_num(&l) - to_num(&r);
        out = ev_num(op == 6 ? c > 0 : op == 7 ? c < 0 : op == 8 ? c >= 0 : c <= 0);
        break;
    }
    case 10: out = ev_num((double)((int64_t)to_num(&l) | (int64_t)to_num(&r))); break;
    case 11: out = ev_num((double)((int64_t)to_num(&l) & (int64_t)to_num(&r))); break;
    case 12: out = ev_num((double)((int64_t)to_num(&l) << ((int)to_num(&r) & 63))); break;
    case 13: out = ev_num((double)((int64_t)to_num(&l) >> ((int)to_num(&r) & 63))); break;
    case 14:
        if (l.t == T_STR || r.t == T_STR) {
            char *a = to_text(&l), *b = to_text(&r);
            char *s = malloc(strlen(a) + strlen(b) + 1);
            strcpy(s, a);
            strcat(s, b);
            out = ev_str(s);
            free(a);
            free(b);
            free(s);
        } else
            out = ev_num(to_num(&l) + to_num(&r));
        break;
    case 15: out = ev_num(to_num(&l) - to_num(&r)); break;
    case 16: out = ev_num(to_num(&l) * to_num(&r)); break;
    case 17: {
        double dv = to_num(&r);
        if (dv == 0) {
            fail(x, "division by zero");
            out = ev_num(0);
        } else
            out = ev_num(to_num(&l) / dv);
        break;
    }
    case 18: {
        int64_t dv = (int64_t)to_num(&r);
        out = ev_num(dv ? (double)((int64_t)to_num(&l) % dv) : 0);
        break;
    }
    case 19: out = ev_num(pow(to_num(&l), to_num(&r))); break;
    case 3:
        out.t = T_SLICE;
        out.n = to_num(&l);
        out.n2 = to_num(&r);
        break;
    case 36:
        out.t = T_PAIR;
        out.a = malloc(sizeof(EV));
        out.b = malloc(sizeof(EV));
        *out.a = l;
        *out.b = r;
        return out;
    default: fail(x, "operator not supported yet"); break;
    }
    ev_free(&l);
    ev_free(&r);
    return out;
}
static uint8_t compound(uint8_t op) {
    return op == 28   ? 14
           : op == 29 ? 16
           : op == 30 ? 17
           : op == 31 ? 19
           : op == 32 ? 15
           : op == 41 ? 10
           : op == 42 ? 11
           : op == 43 ? 18
                      : 0;
}

static EV eval(Ctx *x, Node *nd, int i) {
    if (i < 0 || x->err) return ev_err();
    Node *k = &nd[i];
    const uint8_t *p = x->d + k->off;
    switch (k->kind) {
    case 'B':
    case 'b': return ev_num(p[0]);
    case 'I':
    case 'i': {
        uint16_t v;
        memcpy(&v, p, 2);
        return ev_num(v);
    }
    case 'L':
    case 'l': {
        uint32_t v;
        memcpy(&v, p, 4);
        return ev_num(v);
    }
    case 'Z': {
        double v;
        memcpy(&v, p, 8);
        return ev_num(v);
    }
    case 'S': {
        uint16_t l;
        memcpy(&l, p, 2);
        char *s = strndup((const char *)p + 2, l);
        EV e = ev_str(s);
        free(s);
        return e;
    }
    case 'K': {
        EV e = {0};
        e.t = T_EMPTY;
        return e;
    }
    case 'f': {
        uint32_t i;
        memcpy(&i, p, 4);
        if (!i || i > ncode) { fail(x, "invalid function index"); return ev_err(); }
        LambdaCode code = lambda_code[i - 1];
        return ev_form(lambda_id(x, code.data, code.length));
    }
    case 'F': {
        uint32_t l;
        memcpy(&l, p, 4);
        return ev_form(lambda_id(x, x->data + k->off + 4, l));
    }
    case 'R': {
        uint16_t idx;
        memcpy(&idx, p, 2);
        uint32_t f = ref_form(x, idx);
        return ev_form(f ? FORM_ID(f) : 0);
    }
    case 'G': {
        uint16_t idx;
        memcpy(&idx, p, 2);
        uint32_t f = ref_form(x, idx);
        if (!f || FORM_TYPE(f) != FT_GLOB) {
            fail(x, "global not found");
            return ev_err();
        }
        EV e = {0};
        e.t = T_GLOBAL;
        e.form = f;
        return e;
    }
    case 'V': {
        uint16_t ri, vi;
        memcpy(&ri, p + 1, 2);
        memcpy(&vi, p + 3, 2);
        uint32_t var = find_var(locals_of(x, ri), vi);
        if (!var) {
            fail(x, "variable not found");
            return ev_err();
        }
        EV e = {0};
        e.t = T_VAR;
        e.var = var;
        e.vt = p[0];
        return e;
    }
    case 'X': {
        uint16_t ri, op;
        memcpy(&ri, p, 2);
        memcpy(&op, p + 2, 2);
        uint32_t self = x->c->this_obj;
        if (ri) {
            self = ref_form(x, ri);
            if (!self) {
                fail(x, "command called on a reference that doesn't exist");
                return ev_err();
            }
        }
        return run_command(x, op, k->off + 6, self);
    }
    case 'x': fail(x, "a .command without its reference"); return ev_err();
    case 'O': break;
    default: fail(x, "token not supported yet"); return ev_err();
    }
    uint8_t op = k->op;
    if (op == 1 || op == 2) {   // || &&: the right side only when it decides
        EV l = eval_r(x, nd, k->a);
        int lt = truth(&l);
        ev_free(&l);
        if ((op == 1 && lt) || (op == 2 && !lt)) return ev_num(lt);
        EV r = eval_r(x, nd, k->b);
        int rt = truth(&r);
        ev_free(&r);
        return ev_num(rt);
    }
    if (op == 0) {
        EV t = eval(x, nd, k->a), v = eval_r(x, nd, k->b);
        if (x->err) {
            ev_free(&t);
            ev_free(&v);
            return ev_err();
        }
        EV r = assign(x, &t, v);
        ev_free(&t);
        return r;
    }
    if (compound(op)) {
        EV t = eval(x, nd, k->a), probe = t;
        if (t.t == T_ELEM && t.key.type == V_STR) probe.key.s = strdup(t.key.s);   // rvalue frees an element's key
        EV cur = rvalue(x, probe);
        EV v = binary(x, compound(op), cur, eval_r(x, nd, k->b));
        if (x->err) {
            ev_free(&t);
            ev_free(&v);
            return ev_err();
        }
        EV r = assign(x, &t, v);
        ev_free(&t);
        return r;
    }
    if (op == 24 || op == 35) return subscript(x, eval(x, nd, k->a), eval_r(x, nd, k->b));
    if (op == 40) {   // reference.command
        EV l = eval_r(x, nd, k->a);
        Node *c = &nd[k->b];
        if (c->kind != 'x' && c->kind != 'X') {
            ev_free(&l);
            fail(x, ". without a command");
            return ev_err();
        }
        uint32_t f = l.t == T_FORM && l.form ? fx->lookup_form(l.form) : 0;
        ev_free(&l);
        if (!f) {
            fail(x, "command called on an empty reference");
            return ev_err();
        }
        uint16_t opc;
        memcpy(&opc, x->d + c->off + 2, 2);
        return run_command(x, opc, c->off + 6, f);
    }
    if (arity(op) == 1) {
        EV v = eval_r(x, nd, k->a), r = ev_err();
        switch (op) {
        case 20: r = ev_num(-to_num(&v)); break;
        case 21: r = ev_num(!truth(&v)); break;
        case 44: r = ev_num((double)~(int64_t)to_num(&v)); break;
        case 27: {
            char *s = to_text(&v);
            r = ev_str(s);
            free(s);
            break;
        }
        case 33: r = ev_num(v.t == T_STR ? strtod(v.s, NULL) : to_num(&v)); break;
        case 37: {
            uint32_t id = fme_arr_new(ARR_ARRAY, x->mod);
            Val val = to_val(&v);
            fme_arr_push(id, &val);
            r = ev_arr(id);
            break;
        }
        case 34: {
            Arr *a = v.t == T_ARR ? fme_arr(v.arr) : NULL;
            if (a && a->n) {
                Val *e = &a->el[0].v; /* a string map with "value" (a ForEach iterator): that element */
                if (a->kind == ARR_STRINGMAP) {
                    Val k = {.type = V_STR, .s = (char *)"value"};
                    Val *ve = fme_arr_get(v.arr, &k);
                    if (ve) e = ve;
                }
                r = e->type == V_NUM    ? ev_num(e->n)
                    : e->type == V_FORM ? ev_form(e->form)
                    : e->type == V_STR  ? ev_str(e->s)
                                        : ev_arr(e->arr);
            } else
                fail(x, "* on an empty array");
            break;
        }
        }
        ev_free(&v);
        return r;
    }
    return binary(x, op, eval_r(x, nd, k->a), eval_r(x, nd, k->b));
}

// one argument expression at data offset *off (its length first); *off moves past it
static EV eval_at(Ctx *x, uint32_t *off, int want_lvalue) {
    uint16_t len;
    memcpy(&len, x->d + *off, 2);
    static Node pool[24][MAXN];
    static int depth;
    if (depth >= 24 || len < 2) {
        fail(x, "expression nested too deep");
        return ev_err();
    }
    Node *nd = pool[depth++];
    int root = build(x, *off + 2, *off + len, nd);
    EV r;
    if (root < 0) {
        fail(x, "expression can't be read (a token this engine doesn't know yet)");
        r = ev_err();
    } else
        r = want_lvalue ? eval(x, nd, root) : eval_r(x, nd, root);
    depth--;
    *off += len;
    return r;
}
static Ctx ctx_of(const FMECall *c) {
    Ctx x = {c, gp(c->script_data), c->script_data, c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff, 0};
    x.d = gp(c->script_data);
    return x;
}
// a command's arguments: up to max values (lvalues kept when lv has their bit set); returns how many, -1 on error
static int args(const FMECall *c, Ctx *x, EV *out, int max, unsigned lv) {
    *x = ctx_of(c);
    uint32_t off = rds32(c->opcode_offset_ptr);
    int n = x->d[off++];
    for (int i = 0; i < n; i++) {
        EV e = eval_at(x, &off, (lv >> i) & 1);
        if (i < max)
            out[i] = e;
        else
            ev_free(&e);
    }
    wrs32(c->opcode_offset_ptr, off);
    if (x->err) {
        for (int i = 0; i < n && i < max; i++)
            ev_free(&out[i]);
        return -1;
    }
    return n < max ? n : max;
}
static void free_args(EV *a, int n) {
    for (int i = 0; i < n; i++)
        ev_free(&a[i]);
}

// ---- flow: Let, eval, while / loop / continue / break ----
static int c_let(const FMECall *c, double *r) {
    Ctx x;
    EV a[1];
    int n = args(c, &x, a, 1, 0);
    if (n > 0) free_args(a, n);
    *r = 0;
    return 1;
}
static int c_eval(const FMECall *c, double *r) {
    const uint8_t *d0 = gp(c->script_data + rds32(c->opcode_offset_ptr));
    if (d0[0] ==
        0xFE) {   // the expression is kept outside the script (fme_compile.c: too long for the game's if compiler)
        uint32_t blob;
        memcpy(&blob, d0 + 1, 4);
        wrs32(c->opcode_offset_ptr, rds32(c->opcode_offset_ptr) + 9);
        uint32_t op = gcalloc(1, 4);
        FMECall c2 = *c;
        c2.script_data = blob;
        c2.opcode_offset_ptr = op;
        int ok = c_eval(&c2, r);
        gfree(op);
        return ok;
    }
    Ctx x;
    EV a[1];
    int n = args(c, &x, a, 1, 0);
    *r = n > 0 ? truth(&a[0]) : 0;
    if (n > 0) free_args(a, n);
    return 1;
}

int fme_trace_gate;
static int32_t pending_jump = -1;
void fme_script_step(
    CPU *c) {   // ScriptRunner::Run at 0x5e102c: [ebp-0x3c] the line's data offset, [ebp-0x14] its size
    static long trace = -2;
    if (trace == -2) {
        const char *t = getenv("FME_TRACE_SCRIPT");
        trace = t ? strtol(t, NULL, 16) : -1;
    }
    if (trace >= 0 && !fme_trace_gate && getenv("FME_TRACE_ALWAYS")) fme_trace_gate = 1;
    if (trace >= 0 &&
        fme_trace_gate) {   // every line a script runs (from the first key handler call on): its data offset, size and the opcode before it
        uint32_t s = rds32(c->ebp + 8);
        if (s >= 0x10000 && (rds32(s + 0xc) & 0xFFFFFF) == ((uint32_t)trace & 0xFFFFFF)) {
            static int n;
            uint32_t off = rds32(c->ebp - 0x3c), d = rds32(s + 0x30);
            if (n++ < 200000) {
                char hx[200];
                int o = 0, sz = (int)rds32(c->ebp - 0x14);
                for (int k = 0; k < sz && k < 60; k++)
                    o += snprintf(hx + o, sizeof hx - (size_t)o, "%02x ", rds8(d + off + (uint32_t)k));
                fx->log("trace %08X: line at %u size %d, opcode %02x%02x: %s", rds32(s + 0xc), off, sz,
                        rds8(d + off - 3), rds8(d + off - 4), o ? hx : "");
            }
            {
                static int listed;
                uint32_t el = rds32(c->ebp + 0x10);   // once: the ids in the variable list the script runs with
                if (!listed && getenv("FME_TRACE_LOCALS") && el > 0x10000 && rds32(el) == s) {
                    listed = 1;
                    char ids[1500];
                    int o2 = 0, k2 = 0;
                    for (uint32_t node = rds32(el + 0xc); node && o2 < 1480; node = rds32(node + 4)) {
                        uint32_t v = rds32(node);
                        if (v) {
                            o2 += snprintf(ids + o2, sizeof ids - (size_t)o2, "%x ", rds32(v));
                            k2++;
                        }
                    }
                    uint32_t q = rds32(s + 0x40);
                    fx->log(
                        "trace: script %08X runs with variable list %08X (%d variables; the script declares %u; its quest's list %08X): %s",
                        rds32(s + 0xc), el, k2, rds32(s + 0x18), q > 0x10000 ? rds32(q + 0x5c) : 0, ids);
                }
            }
            {
                static long tv = -2;
                if (tv == -2) {
                    const char *t = getenv("FME_TRACE_VAR");
                    tv = t ? strtol(t, NULL, 16) : -1;
                }   // one variable's value at every if / elseif
                uint32_t op = rds16(d + off - 4), ev = rds32(c->ebp + 0x14);
                if (tv >= 0 && (op == 0x16 || op == 0x18))
                    for (int q = 0; q < 6; q++) {
                        uint32_t cand = rds32(c->ebp + 8 + 4u * (uint32_t)q);
                        (void)ev;
                        uint32_t v = cand > 0x10000 && cand < 0xF0000000u && fx->g2h(cand) && rds32(cand) == s
                                         ? find_var(cand, (uint32_t)tv)
                                         : 0;
                        if (v) {
                            uint32_t id = rds32(v + 8);
                            uint32_t f = fx->lookup_form(id);
                            fx->log("trace: var %lx = %08X %08X -> form %08X type %d base %08X (locals arg %d)", tv,
                                    rds32(v + 12), id, f, f ? rds8(f + 4) : -1,
                                    f && rds8(f + 4) >= 58 ? rds32(f + 0x20) : 0, q);
                            break;
                        }
                    }
            }
        }
    }
    if (pending_jump < 0) return;
    wrs32(c->ebp - 0x14, (uint32_t)pending_jump - rds32(c->ebp - 0x3c));
    pending_jump = -1;
}
// The game's script runner keeps the nesting of if blocks (ScriptRunner +0x20: depth, +0x24: a flag word per level).
// A jump out of an if (continue, break, or the loop's end reached from inside one) skips its endif, so every loop
// jump puts the nesting back to what it was at the while line; left alone, the depth climbs each time round and the
// flag words run off the end of the runner into the heap.
// Which runner is running a script: fme_script_runner (hooks.txt, ScriptRunner::Run's entry) notes each run.
typedef struct {
    uint32_t script, runner, esp;
} Run;
static Run runs[64];
static int nruns;
uint32_t fme_last_script;   // the script the last ScriptRunner::Run started (named in the game's script warnings)
void fme_script_runner(CPU *c) {
    fme_last_script = rds32(c->esp + 4);
    while (nruns && runs[nruns - 1].esp <= c->esp)
        nruns--;   // runs that have returned
    if (nruns < 64) runs[nruns++] = (Run){rds32(c->esp + 4), c->ecx, c->esp};
}
static uint32_t runner_of(const FMECall *c) {
    uint32_t esp = c->cpu ? ((CPU *)c->cpu)->esp : 0;
    while (nruns && runs[nruns - 1].esp <= esp)
        nruns--;
    for (int i = nruns - 1; i >= 0; i--)
        if (runs[i].script == c->script) return runs[i].runner;
    return 0;
}
typedef struct {
    uint32_t script, locals, cond, start, end, iters, runner, ifn, ifflag;
    int fe;
    uint32_t src, idx, itvar, itarr;
    char *str;
    uint32_t keyvar;   // ForEachAlt: the variables the value and the key go into (0: none), and their types
    uint8_t valtype, keytype;
} Loop;   // fe: 1 over an array's copy (src), 2 over a string's characters, 3 ForEachAlt over an array's copy
static Loop loops[64];
static int nloops;
static void if_note(const FMECall *c, Loop *l) {
    l->runner = runner_of(c);
    l->ifn = l->runner ? rds32(l->runner + 0x20) : 0;
    if (l->ifn > 9) {
        l->runner = 0;
        return;
    }
    l->ifflag = l->runner ? rds32(l->runner + 0x24 + 4 * l->ifn) : 0;
}
static void if_restore(const Loop *l) {
    if (!l->runner) return;
    uint32_t n = rds32(l->runner + 0x20);
    for (uint32_t i = l->ifn + 1; i <= n && i < 10; i++)
        wrs32(l->runner + 0x24 + 4 * i, 0);
    wrs32(l->runner + 0x24 + 4 * l->ifn, l->ifflag);
    wrs32(l->runner + 0x20, l->ifn);
}
static int loop_test(const FMECall *c, uint32_t cond) {   // the while line's expression, evaluated again
    Ctx x = ctx_of(c);
    uint32_t off = cond + 1;
    EV e = eval_at(&x, &off, 0);
    int t = !x.err && truth(&e);
    ev_free(&e);
    return t;
}
static int c_while(const FMECall *c, double *r) {
    *r = 0;
    uint32_t d = rds32(c->opcode_offset_ptr);
    const uint8_t *p = gp(c->script_data + d);
    uint32_t end;
    memcpy(&end, p, 4);
    uint16_t len;
    memcpy(&len, p + 5, 2);
    while (nloops && loops[nloops - 1].locals == c->locals && loops[nloops - 1].cond >= d + 4)
        nloops--;   // left without ending
    if (!loop_test(c, d + 4)) {
        pending_jump = (int32_t)end;
        return 1;
    }
    if (nloops < 64) {
        loops[nloops] = (Loop){c->script, c->locals, d + 4, d + 5 + len, end, 0, 0, 0, 0, 0, 0, 0, 0, 0, NULL};
        if_note(c, &loops[nloops++]);
    }
    return 1;
}
// ForEach: the next element into the iterator (an array: a string map with "key" and "value"; a string: one
// character); 0 when there are no more
static int fe_step(const FMECall *c, Loop *l) {
    Ctx x = ctx_of(c);
    if (l->fe == 3) {   // ForEachAlt: the value and the key straight into variables
        Arr *ar = fme_arr(l->src);
        if (!ar || l->idx >= ar->n) return 0;
        const ArrEl *el = &ar->el[l->idx++];
        if (l->keyvar) {
            EV t = {.t = T_VAR, .var = l->keyvar, .vt = l->keytype};
            assign(&x, &t, el->key.type == V_STR ? ev_str(el->key.s) : ev_num(el->key.n));
        }
        if (l->itvar) {
            // the variable has to be of the value's kind (a number into a float or an integer, a string, an array,
            // a form into a ref): otherwise NVSE reports it and the loop ends
            int ok = el->v.type == V_NUM    ? l->valtype <= 1
                     : el->v.type == V_STR  ? l->valtype == 2
                     : el->v.type == V_ARR  ? l->valtype == 3
                     : el->v.type == V_FORM ? l->valtype == 4
                                            : 0;
            if (!ok) {
                fail(&x, "ForEachAlt: the value variable isn't of the kind of the array's values");
                return 0;
            }
            EV t = {.t = T_VAR, .var = l->itvar, .vt = l->valtype};
            assign(&x, &t,
                   el->v.type == V_STR    ? ev_str(el->v.s)
                   : el->v.type == V_ARR  ? ev_arr(el->v.arr)
                   : el->v.type == V_FORM ? ev_form(el->v.form)
                                          : ev_num(el->v.n));
        }
        return 1;
    }
    if (l->fe == 1) {
        Arr *ar = fme_arr(l->src);
        if (!ar || l->idx >= ar->n) return 0;
        uint32_t m = fme_arr_new(ARR_STRINGMAP, x.mod);
        Val k = {.type = V_STR, .s = (char *)"key"};
        fme_arr_set(m, &k, &fme_arr(l->src)->el[l->idx].key);
        k.s = (char *)"value";
        fme_arr_set(m, &k, &fme_arr(l->src)->el[l->idx].v);
        wrsd(l->itvar + 8, m);
        l->idx++;
        return 1;
    }
    if (!l->str || l->idx >= strlen(l->str)) return 0;
    char ch[2] = {l->str[l->idx++], 0};
    EV t = {0};
    t.t = T_VAR;
    t.var = l->itvar;
    t.vt = 2;
    assign(&x, &t, ev_str(ch));
    return 1;
}
static void fe_done(Loop *l) {
    if (l->fe == 1 || l->fe == 3) fme_arr_destroy(l->src);
    free(l->str);
    l->str = NULL;
    l->fe = 0;
}
static uint32_t copy_array(uint32_t src, uint8_t mod, int deep);
static int c_foreach(const FMECall *c,
                     double *r) {   // ForEach iterator <- source: the offset past its loop, then the expression
    *r = 0;
    uint32_t d = rds32(c->opcode_offset_ptr);
    const uint8_t *p = gp(c->script_data + d);
    uint32_t end;
    memcpy(&end, p, 4);
    uint16_t len;
    memcpy(&len, p + 5, 2);
    wrs32(c->opcode_offset_ptr, d + 5 + len);
    while (nloops && loops[nloops - 1].locals == c->locals && loops[nloops - 1].cond >= d + 4) {
        fe_done(&loops[nloops - 1]);
        nloops--;
    }
    Ctx x = ctx_of(c);
    Node nd[MAXN];
    int root = build(&x, d + 7, d + 5 + len, nd);
    if (root < 0 || nd[root].kind != 'O' || nd[root].op != 26 || nloops >= 64) {
        fail(&x, "ForEach: expected iterator <- source");
        pending_jump = (int32_t)end;
        return 1;
    }
    EV it = eval(&x, nd, nd[root].a), src = eval_r(&x, nd, nd[root].b);
    Loop l = {c->script, c->locals, d + 4, d + 5 + len, end, 0, 0, 0, 0, 0, 0, 0, it.t == T_VAR ? it.var : 0, 0, NULL};
    if (!l.itvar || x.err) {
        ev_free(&src);
        pending_jump = (int32_t)end;
        return 1;
    }
    if (src.t == T_ARR) {
        l.fe = 1;
        l.src = copy_array(src.arr, x.mod, 0);
    } else if (src.t == T_STR) {
        l.fe = 2;
        l.str = strdup(src.s);
    } else {
        fail(&x, "ForEach: the source isn't an array or a string");
        ev_free(&src);
        pending_jump = (int32_t)end;
        return 1;
    }
    ev_free(&src);
    if_note(c, &l);
    if (!fe_step(c, &l)) {
        fe_done(&l);
        pending_jump = (int32_t)end;
        return 1;
    }
    loops[nloops++] = l;
    return 1;
}
static int c_loop(const FMECall *c, double *r) {
    *r = 0;
    if (!nloops || loops[nloops - 1].locals != c->locals) return 1;
    Loop *l = &loops[nloops - 1];
    if_restore(l);
    if (l->fe) {
        if (++l->iters <= 100000 && fe_step(c, l))
            pending_jump = (int32_t)l->start;
        else {
            fe_done(l);
            nloops--;
        }
        return 1;
    }
    static int tr = -1;
    if (tr < 0) tr = getenv("FME_LOOP_TRACE") != NULL;
    if (tr && (l->iters < 3 || l->iters == 20000)) {   // the variables in the loop's condition
        static int w;
        Ctx x = ctx_of(c);
        uint16_t len;
        memcpy(&len, x.d + l->cond + 1, 2);
        Node nd[MAXN];
        int root = build(&x, l->cond + 3, l->cond + 1 + len, nd);
        for (int i = 0; root >= 0 && i <= root && w < 60; i++)
            if (nd[i].kind == 'V' || nd[i].kind == 'X') {
                EV e = eval(&x, nd, i);
                uint32_t var = e.t == T_VAR ? e.var : 0;
                e = rvalue(&x, e);
                fx->log("loop %08X@%u turn %u: token %d (%c) var %08x = %g (type %d)", FORM_ID(c->script), l->cond,
                        l->iters, i, nd[i].kind, var, to_num(&e), e.t);
                ev_free(&e);
                w++;
            }
    }
    if (++l->iters > 20000) {   // a loop that never ends would hang the game: stop it and say where
        static int w;
        if (w++ < 10)
            fx->log("script %08X: the loop at offset %u ran 20000 times, stopped", FORM_ID(c->script), l->cond);
        nloops--;
        return 1;
    }
    if (loop_test(c, l->cond))
        pending_jump = (int32_t)l->start;
    else
        nloops--;
    return 1;
}
static int c_continue(const FMECall *c, double *r) {
    *r = 0;
    if (!nloops || loops[nloops - 1].locals != c->locals) return 1;
    Loop *l = &loops[nloops - 1];
    if_restore(l);
    if (l->fe) {
        if (++l->iters <= 100000 && fe_step(c, l))
            pending_jump = (int32_t)l->start;
        else {
            pending_jump = (int32_t)l->end;
            fe_done(l);
            nloops--;
        }
        return 1;
    }
    if (++l->iters > 20000) {
        pending_jump = (int32_t)l->end;
        nloops--;
        return 1;
    }
    if (loop_test(c, l->cond))
        pending_jump = (int32_t)l->start;
    else {
        pending_jump = (int32_t)l->end;
        nloops--;
    }
    return 1;
}
static int c_break(const FMECall *c, double *r) {
    *r = 0;
    if (!nloops || loops[nloops - 1].locals != c->locals) return 1;
    if_restore(&loops[nloops - 1]);
    fe_done(&loops[nloops - 1]);
    pending_jump = (int32_t)loops[--nloops].end;
    return 1;
}

// ---- ResetQuest from the quest's own running script (MCM does it) ----
// TESQuest::Reset (0x60d720) deletes the quest's variable list and makes a new one. The script that called it goes on
// with the deleted list for the rest of its run. On Windows that works because freed memory keeps its contents; here
// the heap reuses it at once ("Variable ID not found", then a fault). So that one delete (ScriptLocals' deleting
// destructor 0x41af70 called from 0x60d858) is put off to the next frame (hooks.txt).
static uint32_t kept_locals[64];
static int nkept, keep_bypass;
int fme_keep_locals(CPU *c) {
    if (keep_bypass || rds32(c->esp) != 0x0060d85du || nkept >= 64) return 0;
    kept_locals[nkept++] = c->ecx;
    c->eax = c->ecx;
    return 1;
}
void fme_kept_locals_frame(void) {
    keep_bypass = 1;
    for (int i = 0; i < nkept; i++) {
        uint32_t one = 1;
        fx->call_this(0x0041af70u, kept_locals[i], 1, &one);
    }
    nkept = 0;
    keep_bypass = 0;
}

// ---- Label n / Goto n (NVSE): Goto continues at the line after the Label of that number, once that Label has run in
// this script with these variables. The if nesting is put back to what it was at the Label. ----
typedef struct {
    uint32_t script, locals, id, next, runner, ifn, flags[10];
} LabelAt;
static LabelAt labels[256];
static int nlabels;
static LabelAt *label_find(const FMECall *c, uint32_t id) {
    for (int i = 0; i < nlabels; i++)
        if (labels[i].script == c->script && labels[i].locals == c->locals && labels[i].id == id) return &labels[i];
    return NULL;
}
int fme_c_label(const FMECall *c, double *r) {
    FMEArg a[1];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->extract_args(c, a, 1)) return 1;
    uint32_t id = a[0].type == FME_PARAM_ABSENT ? 0 : a[0].u;
    LabelAt *l = label_find(c, id);
    if (!l) {
        static int at;
        l = nlabels < 256 ? &labels[nlabels++] : &labels[at++ % 256];
    }
    l->script = c->script;
    l->locals = c->locals;
    l->id = id;
    l->next = rds32(c->opcode_offset_ptr);
    if (getenv("FME_TRACE_SCRIPT"))
        fx->log("trace: Label %u in script %08X: next line at %u", id, rds32(c->script + 0xc), l->next);
    l->runner = runner_of(c);
    l->ifn = l->runner ? rds32(l->runner + 0x20) : 0;
    if (l->ifn > 9) l->runner = 0;
    for (uint32_t i = 0; l->runner && i < 10; i++)
        l->flags[i] = rds32(l->runner + 0x24 + 4 * i);
    return 1;
}
int fme_c_goto(const FMECall *c, double *r) {
    FMEArg a[1];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->extract_args(c, a, 1)) return 1;
    LabelAt *l = label_find(c, a[0].type == FME_PARAM_ABSENT ? 0 : a[0].u);
    if (!l) return 1;
    if (getenv("FME_TRACE_SCRIPT"))
        fx->log("trace: Goto %u in script %08X -> offset %u (now %u)", l->id, rds32(c->script + 0xc), l->next,
                rds32(c->opcode_offset_ptr));
    if (l->runner && l->runner == runner_of(c)) {
        for (uint32_t i = 0; i < 10; i++)
            wrs32(l->runner + 0x24 + 4 * i, l->flags[i]);
        wrs32(l->runner + 0x20, l->ifn);
    }
    pending_jump = (int32_t)l->next;
    return 1;
}

// ---- arrays and strings as expressions ----
#define ARGS(n, lv)                                                                                                    \
    Ctx x;                                                                                                             \
    EV a[n];                                                                                                           \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    int na = args(c, &x, a, n, lv);                                                                                    \
    if (na < 0) return 1
#define DONE                                                                                                           \
    free_args(a, na);                                                                                                  \
    return 1
// ShowOff compiles these parameters with the NVSE expression evaluator (one-byte count).
double fme_cached_ini(const FMECall *, const char *, const char *, double);
int fme_clear_ini(const char *);
int fme_save_ini(const char *);
int fme_showoff_read(const FMECall *c, double *r) {
    ARGS(3, 0);
    if (na && a[0].t == T_STR)
        *r = fme_cached_ini(c, a[0].s, na > 1 && a[1].t == T_STR ? a[1].s : "", na > 2 ? to_num(&a[2]) : 0);
    DONE;
}
int fme_showoff_string(const FMECall *c, double *r) {
    const char *fme_cached_string(const FMECall *, const char *, const char *, const char *);
    ARGS(3, 0);
    const char *file = na > 1 && a[1].t == T_STR ? a[1].s : "";
    const char *fallback = na > 2 && a[2].t == T_STR ? a[2].s : "";
    const char *s = na && a[0].t == T_STR ? fme_cached_string(c, a[0].s, file, fallback) : fallback;
    *r = fme_str_new(s, x.mod);
    DONE;
}
int fme_showoff_clear(const FMECall *c, double *r) {
    ARGS(2, 0);
    if (na == 2 && a[0].t == T_STR && to_num(&a[1]) == 0) *r = fme_clear_ini(a[0].s);
    DONE;
}
int fme_showoff_save(const FMECall *c, double *r) {
    ARGS(1, 0);
    if (na == 1 && a[0].t == T_STR) *r = fme_save_ini(a[0].s);
    DONE;
}

static Arr *arr_of(const EV *e) {
    return e->t == T_ARR ? fme_arr(e->arr) : NULL;
}
static int c_ar_size(const FMECall *c, double *r) {
    ARGS(2, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    *r = ar ? (double)ar->n : -1.0;
    DONE;
}
static int c_ar_haskey(const FMECall *c, double *r) {
    ARGS(2, 0);
    if (na == 2 && arr_of(&a[0])) {
        Val k = to_val(&a[1]);
        *r = fme_arr_get(a[0].arr, &k) != NULL;
    }
    DONE;
}
static int same(const Val *v, const EV *e) {
    return v->type == V_NUM    ? e->t == T_NUM && v->n == e->n
           : v->type == V_FORM ? (e->t == T_FORM && v->form == e->form)
           : v->type == V_STR  ? e->t == T_STR && !strcasecmp(v->s, e->s)
           : v->type == V_ARR  ? e->t == T_ARR && v->arr == e->arr
                               : 0;
}
static int c_ar_find(const FMECall *c,
                     double *r) {   // ar_Find value array: the key (a number here; -99999 when missing)
    int wanted = side_want;
    side_want = 0;
    ARGS(3, 0);
    *r = -99999;
    Arr *ar = na >= 2 ? arr_of(&a[1]) : NULL;
    for (uint32_t i = 0; ar && i < ar->n; i++)
        if (same(&ar->el[i].v, &a[0])) {
            if (ar->el[i].key.type == V_NUM)
                *r = ar->el[i].key.n;
            else if (wanted) {
                if (side_on) ev_free(&side);
                side = ev_str(ar->el[i].key.s);
                side_on = 1;
            } else
                *r = fme_str_new(ar->el[i].key.s, x.mod);
            break;
        }
    DONE;
}
static int c_ar_append(const FMECall *c, double *r) {
    ARGS(2, 0);
    if (na == 2 && arr_of(&a[0])) {
        Val v = to_val(&a[1]);
        fme_arr_push(a[0].arr, &v);
        *r = 1;
    }
    DONE;
}
static int c_ar_erase(const FMECall *c, double *r) {
    ARGS(2, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    if (!ar) {
        DONE;
    }
    if (na < 2 || a[1].t == T_EMPTY) {
        while (ar->n) {
            Val k = ar->el[ar->n - 1].key;
            Val kc = k;
            if (k.type == V_STR) kc.s = strdup(k.s);
            fme_arr_erase(a[0].arr, &kc);
            if (kc.type == V_STR) free(kc.s);
            (*r)++;
        }
    } else if (a[1].t == T_SLICE) {
        for (double i = a[1].n2; i >= a[1].n; i--) {
            Val k = {.type = V_NUM, .n = i};
            *r += fme_arr_erase(a[0].arr, &k);
        }
    } else {
        Val k = to_val(&a[1]);
        *r = fme_arr_erase(a[0].arr, &k);
    }
    DONE;
}
static int c_ar_keys(const FMECall *c, double *r) {
    ARGS(1, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    for (uint32_t i = 0; ar && i < ar->n; i++)
        fme_arr_push(id, &ar->el[i].key);
    DONE;
}
static int c_ar_list(const FMECall *c, double *r) {
    ARGS(20, 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    for (int i = 0; i < na; i++) {
        Val v = to_val(&a[i]);
        fme_arr_push(id, &v);
    }
    DONE;
}
static int c_ar_map(const FMECall *c, double *r) {   // ar_Map key::value ...: a Map or StringMap by the first key
    ARGS(20, 0);
    int kind = na && a[0].t == T_PAIR && a[0].a->t == T_STR ? ARR_STRINGMAP : ARR_MAP;
    uint32_t id = fme_arr_new(kind, x.mod);
    *r = id;
    for (int i = 0; i < na; i++)
        if (a[i].t == T_PAIR) {
            Val k = to_val(a[i].a), v = to_val(a[i].b);
            fme_arr_set(id, &k, &v);
        }
    DONE;
}
static int c_ar_range(const FMECall *c, double *r) {
    ARGS(3, 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    if (na < 2) {
        DONE;
    }
    double lo = to_num(&a[0]), hi = to_num(&a[1]), st = na > 2 ? to_num(&a[2]) : 1;
    if (st == 0) st = 1;
    // counting down gives an empty array (as xNVSE on Windows: ar_Range 5 1 -2 has no elements)
    for (double v = lo; st > 0 && v <= hi && fme_arr(id)->n < 100000; v += st) {
        Val e = {.type = V_NUM, .n = v};
        fme_arr_push(id, &e);
    }
    DONE;
}
static int c_ar_insert(const FMECall *c,
                       double *r) {   // ar_Insert array index value (Array kind: later elements move up)
    ARGS(3, 0);
    Arr *ar = na == 3 ? arr_of(&a[0]) : NULL;
    if (!ar || ar->kind != ARR_ARRAY) {
        DONE;
    }
    uint32_t at = (uint32_t)(int64_t)to_num(&a[1]);
    if (at > ar->n) {
        DONE;
    }
    Val last = {.type = V_NUM, .n = 0};
    fme_arr_push(a[0].arr, &last);
    ar = fme_arr(a[0].arr);
    for (uint32_t i = ar->n - 1; i > at; i--) {
        Val k = {.type = V_NUM, .n = i};
        Val v = ar->el[i - 1].v;
        if (v.type == V_STR) v.s = strdup(v.s);
        fme_arr_set(a[0].arr, &k, &v);
        if (v.type == V_STR) free(v.s);
    }
    Val k = {.type = V_NUM, .n = at}, v = to_val(&a[2]);
    fme_arr_set(a[0].arr, &k, &v);
    *r = 1;
    DONE;
}
static int c_ar_insertrange(const FMECall *c, double *r) {
    ARGS(3, 0);
    Arr *ar = na == 3 ? arr_of(&a[0]) : NULL, *src = na == 3 ? arr_of(&a[2]) : NULL;
    if (!ar || !src || ar->kind != ARR_ARRAY) {
        DONE;
    }
    uint32_t at = (uint32_t)(int64_t)to_num(&a[1]), cnt = src->n;
    if (at > ar->n) {
        DONE;
    }
    uint32_t old = ar->n;
    for (uint32_t i = 0; i < cnt; i++) {
        Val z = {.type = V_NUM, .n = 0};
        fme_arr_push(a[0].arr, &z);
    }
    ar = fme_arr(a[0].arr);
    for (uint32_t i = old; i-- > at;) {
        Val k = {.type = V_NUM, .n = i + cnt};
        Val v = ar->el[i].v;
        if (v.type == V_STR) v.s = strdup(v.s);
        fme_arr_set(a[0].arr, &k, &v);
        if (v.type == V_STR) free(v.s);
    }
    for (uint32_t i = 0; i < cnt; i++) {
        Val k = {.type = V_NUM, .n = at + i};
        fme_arr_set(a[0].arr, &k, &fme_arr(a[2].arr)->el[i].v);
    }
    *r = 1;
    DONE;
}
static int c_ar_resize(const FMECall *c, double *r) {
    ARGS(3, 0);
    Arr *ar = na >= 2 ? arr_of(&a[0]) : NULL;
    if (!ar || ar->kind != ARR_ARRAY) {
        DONE;
    }
    uint32_t n = (uint32_t)(int64_t)to_num(&a[1]);
    Val pad = na > 2 ? to_val(&a[2]) : (Val){.type = V_NUM, .n = 0};
    while (fme_arr(a[0].arr)->n > n) {
        Val k = {.type = V_NUM, .n = fme_arr(a[0].arr)->n - 1};
        fme_arr_erase(a[0].arr, &k);
    }
    while (fme_arr(a[0].arr)->n < n)
        fme_arr_push(a[0].arr, &pad);
    *r = 1;
    DONE;
}
static uint32_t copy_array(uint32_t src, uint8_t mod, int deep) {
    Arr *s = fme_arr(src);
    if (!s) return 0;
    uint32_t id = fme_arr_new(s->kind, mod);
    for (uint32_t i = 0; i < fme_arr(src)->n; i++) {
        ArrEl *e = &fme_arr(src)->el[i];
        Val v = e->v;
        if (deep && v.type == V_ARR) v.arr = copy_array(v.arr, mod, 1);
        fme_arr_set(id, &e->key, &v);
    }
    return id;
}
// ar_Sort array [descending]: a new array of the elements of the first one's type (numbers or strings), in order;
// ar_SortAlpha: strings, ignoring case
static int sort_desc;
static int sort_cmp(const void *pa, const void *pb) {
    const Val *a = pa, *b = pb;
    int v = a->type == V_STR    ? strcasecmp(a->s, b->s)
            : a->type == V_FORM ? (a->form > b->form) - (a->form < b->form)
                                : (a->n > b->n) - (a->n < b->n);
    return sort_desc ? -v : v;
}
// ar_Sort / ar_SortAlpha array [descending]: the elements of the first element's type, in order; the rest dropped.
// Forms: ar_Sort by form id, ar_SortAlpha by name (a reference by its item's name). Equal ones keep their order.
typedef struct {
    Val v;
    char *name;
    uint32_t at;
} SortEl;
static int sort_alpha;
static int sort_el_cmp(const void *pa, const void *pb) {
    const SortEl *a = pa, *b = pb;
    int v = sort_alpha && a->name ? strcasecmp(a->name, b->name) : sort_cmp(&a->v, &b->v) * (sort_desc ? -1 : 1);
    if (sort_desc) v = -v;
    return v ? v : (a->at > b->at) - (a->at < b->at);
}
static int ar_sort(const FMECall *c, double *r, int alpha) {
    ARGS(2, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    if (ar && ar->n) {
        int ty = ar->el[0].v.type;
        uint32_t n = 0;
        SortEl *v = calloc(ar->n, sizeof *v);
        for (uint32_t i = 0; i < ar->n; i++)
            if (ar->el[i].v.type == ty && ty != V_ARR) {
                v[n].v = ar->el[i].v;
                v[n].at = n;
                if (alpha && ty == V_FORM) {
                    uint32_t f = v[n].v.form ? fx->lookup_form(v[n].v.form) : 0;
                    v[n].name = strdup(f ? fme_form_name(f) : "");
                }
                n++;
            }
        sort_desc = na > 1 && truth(&a[1]);
        sort_alpha = alpha;
        qsort(v, n, sizeof *v, sort_el_cmp);
        for (uint32_t i = 0; i < n; i++) {
            Val e = v[i].v;
            if (e.type == V_STR) e.s = strdup(e.s);
            fme_arr_push(id, &e);
            if (e.type == V_STR) free(e.s);
            free(v[i].name);
        }
        free(v);
    }
    DONE;
}
static int c_ar_sort(const FMECall *c, double *r) {
    return ar_sort(c, r, 0);
}
static int c_ar_sortalpha(const FMECall *c, double *r) {
    return ar_sort(c, r, 1);
}
static int c_sv_split(const FMECall *c,
                      double *r) {   // sv_Split text delimiters: the pieces between any of the delimiter characters
    ARGS(2, 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    if (na == 2 && a[0].t == T_STR && a[1].t == T_STR) {
        char *t = strdup(a[0].s), *save = NULL;
        for (char *w = strtok_r(t, a[1].s, &save); w; w = strtok_r(NULL, a[1].s, &save)) {
            Val e = {.type = V_STR, .s = w};
            fme_arr_push(id, &e);
        }
        free(t);
    }
    DONE;
}
static int c_ar_copy(const FMECall *c, double *r) {
    ARGS(1, 0);
    if (na && arr_of(&a[0])) *r = copy_array(a[0].arr, x.mod, 0);
    DONE;
}
static int c_ar_deepcopy(const FMECall *c, double *r) {
    ARGS(1, 0);
    if (na && arr_of(&a[0])) *r = copy_array(a[0].arr, x.mod, 1);
    DONE;
}
static int key_result(Ctx *x, const Val *k, double *r) {
    if (k->type == V_NUM)
        *r = k->n;
    else
        *r = fme_str_new(k->s, x->mod);
    return 1;
}
// a key to an expression that asked: a string key as a string (not its string variable's number)
#define KEY_OUT(k)                                                                                                     \
    do {                                                                                                               \
        if (wanted && (k).type == V_STR) {                                                                             \
            if (side_on) ev_free(&side);                                                                               \
            side = ev_str((k).s);                                                                                      \
            side_on = 1;                                                                                               \
        } else                                                                                                         \
            key_result(&x, &(k), r);                                                                                   \
    } while (0)
static int c_ar_first(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(1, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    *r = -99999;
    if (ar && ar->n) KEY_OUT(ar->el[0].key);
    DONE;
}
static int c_ar_last(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(1, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    *r = -99999;
    if (ar && ar->n) KEY_OUT(ar->el[ar->n - 1].key);
    DONE;
}
static int c_ar_badnum(const FMECall *c, double *r) {
    (void)c;
    *r = -99999;
    return 1;
}
static int c_ar_badstr(const FMECall *c, double *r) {
    *r = fme_str_new("", c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff);
    return 1;
}
static int c_ar_dump(const FMECall *c, double *r) {
    ARGS(1, 0);
    if (na && a[0].t == T_ARR) fme_arr_dump(a[0].arr, 0);
    DONE;
}
static int c_sv_destruct(const FMECall *c, double *r) {
    ARGS(10, 0x3ff);
    for (int i = 0; i < na; i++)
        if (a[i].t == T_VAR && a[i].vt == 2) {
            fme_str_free((uint32_t)rdsd(a[i].var + 8));
            wrsd(a[i].var + 8, 0);
        }
    DONE;
}
static int ret_text(Ctx *x, double *r, const char *s) {
    *r = fme_str_new(s, x->mod);
    return 1;
}
static int c_tostring(const FMECall *c, double *r) {
    ARGS(1, 0);
    char *s = na ? to_text(&a[0]) : strdup("");
    ret_text(&x, r, s);
    free(s);
    DONE;
}
static int c_tonumber(const FMECall *c, double *r) {
    ARGS(2, 0);
    if (na)
        *r = a[0].t == T_STR ? (na > 1 && truth(&a[1]) ? (double)strtoul(a[0].s, NULL, 16) : strtod(a[0].s, NULL))
                             : to_num(&a[0]);
    DONE;
}
static int c_typeof(const FMECall *c, double *r) {
    ARGS(1, 0);
    const char *t = !na                ? "NULL"
                    : a[0].t == T_NUM  ? "Number"
                    : a[0].t == T_FORM ? "Form"
                    : a[0].t == T_STR  ? "String"
                                       : "NULL";
    if (na && a[0].t == T_ARR) {
        Arr *ar = fme_arr(a[0].arr);
        t = !ar ? "NULL" : ar->kind == ARR_ARRAY ? "Array" : ar->kind == ARR_MAP ? "Map" : "StringMap";
    }
    ret_text(&x, r, t);
    DONE;
}
static int c_assert(const FMECall *c, double *r) {   // Assert expr: says where when it's false
    uint32_t at = rds32(c->opcode_offset_ptr);
    ARGS(1, 0);
    if (!na || !truth(&a[0]))
        fx->console_print("Assertion failed: script %08X, offset %u", c->script ? FORM_ID(c->script) : 0, at);
    *r = na && truth(&a[0]);
    DONE;
}
static int c_print(const FMECall *c, double *r) {
    ARGS(1, 0);
    if (na) {
        char *s = to_text(&a[0]);
        fx->console_print("%s", s);
        free(s);
    }
    DONE;
}
static int c_sv_case(const FMECall *c, double *r, int up) {
    ARGS(1, 0);
    char *s = na ? to_text(&a[0]) : strdup("");
    for (char *p = s; *p; p++)
        *p = (char)(up ? toupper((unsigned char)*p) : tolower((unsigned char)*p));
    ret_text(&x, r, s);
    free(s);
    DONE;
}
static int c_sv_toupper(const FMECall *c, double *r) {
    return c_sv_case(c, r, 1);
}
static int c_sv_tolower(const FMECall *c, double *r) {
    return c_sv_case(c, r, 0);
}
static int c_ternary(const FMECall *c, double *r) {
    ARGS(3, 0);
    if (na == 3) {
        EV *v = truth(&a[0]) ? &a[1] : &a[2];
        *r = v->t == T_STR ? fme_str_new(v->s, x.mod) : to_num(v);
        if (v->t == T_FORM) {
            *r = 0;
            memcpy(r, &v->form, 4);
        }
    }
    DONE;
}

// ---- user functions, lambdas and events ----
// A user function is a script whose one block is "Begin Function { parameters }" (block type 0x0d: version, parameter
// count, then per parameter a variable id and a type). Call runs it through the game's own script runner with fresh
// variables; the block's execute function (the game's block table entry, ours now) lets the runner in only for the
// call in progress and fills the parameters. A lambda (token F: a whole small script inside the expression) becomes a
// Script object of its own that shares its parent's reference list and variables, under a form ID in the unused
// 0xFE range.
#define FNV_SCRIPT_CTOR2 0x005aa0f0u
#define FNV_FORM_NOSAVE2 0x00484490u
#define FNV_SCRIPT_CLONE_LOCALS                                                                                        \
    0x005abf60u                        // Script::CloneLocals (thiscall): a new ScriptLocals with the script's variables
#define FNV_LOCALS_DTOR 0x005a8bc0u    // ScriptLocals::~ScriptLocals (thiscall)
#define FNV_GAME_FREE 0x00401030u      // the game heap's free (cdecl)
#define FNV_SCRIPT_RUNFN 0x005ac1e0u   // Script::Run(owner, variables, container, partial) (thiscall)
#define FNV_BLOCK_TABLE 0x0118e2f0u    // the script block types: 40-byte entries like the command table's
#define FT_SCPT 17
#define LAMBDA_ID 0xFE000000u
#define FILE_SCRIPT_ID 0xFD000000u
typedef struct {
    uint32_t parent, data, locals, script;
} Lambda;
static Lambda lambdas[65536];
static int
    nlambdas;   // never freed: a lambda made inside a called function keeps that call's variables (long-term list)
static uint32_t lambda_id(Ctx *x, uint32_t data, uint32_t len) {
    uint32_t parent = x->c->script, locals = x->c->locals;
    for (int i = 0; i < nlambdas; i++)
        if (lambdas[i].parent == parent && lambdas[i].data == data && lambdas[i].locals == locals)
            return LAMBDA_ID | (uint32_t)i;
    if (nlambdas >= 65536 || !parent) return 0;
    uint32_t s = gcalloc(1, 0x54);
    fx->call_this(FNV_SCRIPT_CTOR2, s, 0, NULL);
    fx->call_this(FNV_FORM_NOSAVE2, s, 0, NULL);
    wrs32(s + 0xc, LAMBDA_ID | (uint32_t)nlambdas);
    memcpy(gp(s + 0x18), gp(parent + 0x18), 0x14);   // the header: variable and reference counts
    wrs32(s + 0x20, len);
    wrs16(s + 0x28, 0);               // its own size; an object script (no quest timer)
    wrs32(s + 0x30, data);   // inline parent data or retained source function
    memcpy(gp(s + 0x44), gp(parent + 0x44), 8);
    memcpy(gp(s + 0x4c), gp(parent + 0x4c), 8);   // shared lists
    lambdas[nlambdas] = (Lambda){parent, data, locals, s};
    return LAMBDA_ID | (uint32_t)nlambdas++;
}
static uint32_t file_script(uint32_t id);
static uint32_t form_or_lambda(uint32_t id) {
    if ((id & 0xFF000000u) == 0xFE000000u) {
        uint32_t i = id & 0xFFFFFF;
        return i < (uint32_t)nlambdas ? lambdas[i].script : 0;
    }
    if ((id & 0xFF000000u) == FILE_SCRIPT_ID) return file_script(id);
    return fx->lookup_form(id);
}
// scripts CompileScript made from files: they are no forms of the game's, so they are found here by the id they got
static struct {
    char path[256];
    uint32_t script;
} file_scripts[256];
static int nfile_scripts;
static uint32_t file_script(uint32_t id) {
    for (int i = 0; i < nfile_scripts; i++)
        if (file_scripts[i].script && FORM_ID(file_scripts[i].script) == id) return file_scripts[i].script;
    return 0;
}
#ifdef TEST_VNV
void fme_test_add_file_script(uint32_t script) {
    if (nfile_scripts < 256) {
        file_scripts[nfile_scripts].path[0] = 0;
        file_scripts[nfile_scripts].script = script;
        nfile_scripts++;
    }
}
uint32_t fme_test_form_or_lambda(uint32_t id) {
    return form_or_lambda(id);
}
#endif
static uint32_t script_of(uint32_t id, uint32_t *locals) {
    *locals = 0;
    if ((id & 0xFF000000u) == LAMBDA_ID) {
        uint32_t i = id & 0xFFFFFF;
        if (i >= (uint32_t)nlambdas) return 0;
        *locals = lambdas[i].locals;
        return lambdas[i].script;
    }
    if ((id & 0xFF000000u) == FILE_SCRIPT_ID) return file_script(id);
    uint32_t f = id ? fx->lookup_form(id) : 0;
    return f && FORM_TYPE(f) == FT_SCPT ? f : 0;
}

typedef struct {
    uint32_t script;
    EV *args;
    int nargs, entered, has;
    EV result;
} Frame;
static Frame frames[48];
static int nframes;
static EV ev_dup(const EV *e) {
    EV r = *e;
    if (e->t == T_STR)
        r.s = strdup(e->s);
    else if (e->t != T_NUM && e->t != T_FORM && e->t != T_ARR)
        r = ev_num(0);
    return r;
}
static EV call_script_s(uint32_t s, uint32_t locals, EV *a, int n, uint32_t this_obj, uint32_t container);
// GetCallingScript: the script that was running when each function call was made (the last one the script runner
// started, put back when a call returns so it stays the running script)
static uint32_t frame_invoker[48], next_invoker;   // next_invoker: set by the commands that call a function
uint32_t fme_invoking_script(uint32_t fn_script) {
    return nframes && frames[nframes - 1].script == fn_script ? frame_invoker[nframes - 1] : 0;
}
static int call_had_result;   // whether the last script called set a value (SetFunctionValue)
static EV call_script(uint32_t id, EV *a, int n, uint32_t this_obj, uint32_t container) {
    uint32_t locals, s = script_of(id, &locals);
    return call_script_s(s, locals, a, n, this_obj, container);
}
static EV call_script_s(uint32_t s, uint32_t locals, EV *a, int n, uint32_t this_obj, uint32_t container) {
    uint32_t id = s ? FORM_ID(s) : 0;
    if (!s || nframes >= 48) {
        static int w;
        if (w++ < 10) fx->log("call: %08X isn't a script that can be called", id);
        return ev_num(0);
    }
    frame_invoker[nframes] = next_invoker;
    next_invoker = 0;
    uint32_t before = fme_last_script;
    frames[nframes++] = (Frame){s, a, n, 0, 0, {0}};
    int32_t jump = pending_jump;
    pending_jump = -1;
    // A called function gets variables of its own (Script::CloneLocals): left to the game, they are a temporary set
    // that is gone when the call returns, and a lambda made inside the function still needs them later (an event
    // handler, CallAfterSeconds). They are freed after the call unless a lambda took them (lambda_id notes it).
    uint32_t own = 0;
    int depth0 = nlambdas;
    if (!locals) {
        own = fx->call_this(FNV_SCRIPT_CLONE_LOCALS, s, 0, NULL);
        locals = own;
    }
    uint32_t ra[4] = {this_obj, locals, container, 1};
    fx->call_this(FNV_SCRIPT_RUNFN, s, 4, ra);
    if (own) {
        int kept = 0;
        for (int i = depth0; i < nlambdas; i++)
            if (lambdas[i].locals == own) kept = 1;
        if (!kept) {
            fx->call_this(FNV_LOCALS_DTOR, own, 0, NULL);
            fx->call(FNV_GAME_FREE, 1, &own);
        }
    }
    pending_jump = jump;
    fme_last_script = before;
    Frame f = frames[--nframes];
    call_had_result = f.has;
    return f.has ? f.result : ev_num(0);
}
static int b_function(const FMECall *c, double *r) {   // the Function block: entered once per call, parameters filled
    *r = 0;
    if (!nframes) return 1;
    Frame *f = &frames[nframes - 1];
    if (f->script != c->script || f->entered) return 1;
    f->entered = 1;
    *r = 1;
    const uint8_t *p = gp(c->script_data + rds32(c->opcode_offset_ptr));
    int np = p[1];
    Ctx x = ctx_of(c);
    for (int i = 0; i < np && i < f->nargs; i++) {
        uint16_t id;
        memcpy(&id, p + 2 + 3 * i, 2);
        uint32_t var = find_var(c->locals, id);
        if (!var) continue;
        EV t = {0};
        t.t = T_VAR;
        t.var = var;
        t.vt = p[4 + 3 * i];
        assign(&x, &t, f->args[i]);
    }
    return 1;
}
// a command's result of any type: to the expression that called it (side), else into the game's double
static void give(Ctx *x, double *r, EV v, int wanted) {
    if (wanted) {
        if (side_on) ev_free(&side);
        side = v;
        side_on = 1;
        return;
    }
    if (v.t == T_FORM) {
        uint64_t u = v.form;
        memcpy(r, &u, 8);
    } else if (v.t == T_STR)
        *r = fme_str_new(v.s, x->mod);
    else
        *r = to_num(&v);
    ev_free(&v);
}
static int c_call(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    *r = 0;
    Ctx x = ctx_of(c);
    uint32_t off = rds32(c->opcode_offset_ptr) + 1;   // past the format version
    EV fn = eval_at(&x, &off, 0), a[16];
    int n = x.err ? 0 : x.d[off++], na = 0;
    for (int i = 0; i < n; i++) {
        EV e = eval_at(&x, &off, 0);
        if (na < 16)
            a[na++] = e;
        else
            ev_free(&e);
    }
    wrs32(c->opcode_offset_ptr, off);
    if (!x.err) next_invoker = c->script;
    if (!x.err)
        give(&x, r,
             call_script(fn.t == T_FORM ? fn.form : (uint32_t)(int64_t)to_num(&fn), a, na, c->this_obj,
                         c->containing_obj),
             wanted);
    free_args(a, na);
    ev_free(&fn);
    return 1;
}
static int c_setfnvalue(const FMECall *c, double *r) {
    Ctx x;
    EV a[1];
    *r = 0;
    int na = args(c, &x, a, 1, 0);
    if (na < 1) return 1;
    for (int i = nframes - 1; i >= 0; i--)
        if (frames[i].script == c->script) {
            if (frames[i].has) ev_free(&frames[i].result);
            frames[i].result = ev_dup(&a[0]);
            frames[i].has = 1;
            break;
        }
    free_args(a, na);
    return 1;
}
static int c_function(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}

// calling a script from outside the engine (events, plugins' commands): numbers in, a number out
double fme_call_script(uint32_t id, const double *args, int n, uint32_t this_obj) {
    EV a[8];
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++)
        a[i] = ev_num(args[i]);
    EV r = call_script(id, a, n, this_obj, 0);
    double v = to_num(&r);
    ev_free(&r);
    return v;
}

// for kNVSE's scripts (fme_knvse.c): a script or user function (a Script, or a lambda's form) called on a reference
// with arguments given as values: by form id (lambdas too), or a Script not in the form table (id 0)
double fme_call_script_vals(uint32_t s, uint32_t id, uint32_t this_obj, const Val *args, int n) {
    if (!s && !id) return 0;
    EV a[8];
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++)
        a[i] = args[i].type == V_STR    ? ev_str(args[i].s)
               : args[i].type == V_FORM ? ev_form(args[i].form)
               : args[i].type == V_ARR  ? ev_arr(args[i].arr)
                                        : ev_num(args[i].n);
    EV r = id ? call_script(id, a, n, this_obj, 0) : call_script_s(s, 0, a, n, this_obj, 0);
    for (int i = 0; i < n; i++)
        ev_free(&a[i]);
    double v = to_num(&r);
    ev_free(&r);
    return v;
}

// ---- NVSE: data a mod keeps for the session, the local time, GetSelfAlt, PluginVersion, PrintF ----
// (behaviour from xNVSE's source, Commands_Scripting.cpp; written here)
// Get/SetModLocalData key [value], ModLocalDataExists key, RemoveModLocalData key, GetAllModLocalData: values (a
// number, a form or a string, never an array) kept per mod under a name compared without case. They are not saved
// with the game and are not cleared when one is loaded. GetAllModLocalData gives them as a string map.
typedef struct {
    uint8_t mod;
    char *key;
    EV v;
} ModData;
static ModData *moddata;
static int nmoddata, capmoddata;
static int moddata_find(uint8_t mod, const char *key) {
    for (int i = 0; i < nmoddata; i++)
        if (moddata[i].mod == mod && !strcasecmp(moddata[i].key, key)) return i;
    return -1;
}
static int c_getmodlocaldata(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    if (na == 1 && a[0].t == T_STR) {
        int i = moddata_find(x.mod, a[0].s);
        if (i >= 0) give(&x, r, ev_dup(&moddata[i].v), wanted);
    }
    DONE;
}
static int c_setmodlocaldata(const FMECall *c, double *r) {
    ARGS(3, 0);
    if (na == 2 && a[0].t == T_STR && a[0].s[0] && (a[1].t == T_NUM || a[1].t == T_FORM || a[1].t == T_STR)) {
        int i = moddata_find(x.mod, a[0].s);
        if (i < 0) {
            if (nmoddata == capmoddata) {
                capmoddata = capmoddata ? capmoddata * 2 : 32;
                moddata = realloc(moddata, sizeof *moddata * (size_t)capmoddata);
            }
            i = nmoddata++;
            moddata[i].mod = x.mod;
            moddata[i].key = strdup(a[0].s);
            moddata[i].v = ev_num(0);
        }
        ev_free(&moddata[i].v);
        moddata[i].v = ev_dup(&a[1]);
        *r = 1;
    }
    DONE;
}
static int c_modlocaldataexists(const FMECall *c, double *r) {
    ARGS(2, 0);
    *r = na == 1 && a[0].t == T_STR && moddata_find(x.mod, a[0].s) >= 0;
    DONE;
}
static int c_removemodlocaldata(const FMECall *c, double *r) {
    ARGS(2, 0);
    int i = na == 1 && a[0].t == T_STR ? moddata_find(x.mod, a[0].s) : -1;
    if (i >= 0) {
        free(moddata[i].key);
        ev_free(&moddata[i].v);
        moddata[i] = moddata[--nmoddata];
        *r = 1;
    }
    DONE;
}
// an array as the result of a command that takes no expression arguments
static void give_arr(double *r, uint32_t id, int wanted) {
    if (wanted) {
        if (side_on) ev_free(&side);
        side = ev_arr(id);
        side_on = 1;
    } else
        *r = id;
}
static int c_getallmodlocaldata(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    Ctx x = ctx_of(c);
    uint8_t mod = x.mod;
    uint32_t id = fme_arr_new(ARR_STRINGMAP, mod);
    for (int i = 0; i < nmoddata; i++)
        if (moddata[i].mod == mod) {
            Val k = {.type = V_STR, .s = moddata[i].key}, v = to_val(&moddata[i].v);
            fme_arr_set(id, &k, &v);
        }
    give_arr(r, id, wanted);
    return 1;
}
// GetUserTime: the computer's local time as a string map (DayOfWeek 1 = Sunday)
static int c_getusertime(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    Ctx x = ctx_of(c);
    uint32_t id = fme_arr_new(ARR_STRINGMAP, x.mod);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    struct tm tm;
    localtime_r(&t, &tm);
    const char *k[8] = {"Year", "Month", "DayOfWeek", "Day", "Hour", "Minute", "Second", "Millisecond"};
    double v[8] = {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_wday + 1, tm.tm_mday,
                   tm.tm_hour,        tm.tm_min,     tm.tm_sec,      (double)(ts.tv_nsec / 1000000)};
    for (int i = 0; i < 8; i++) {
        Val key = {.type = V_STR, .s = (char *)k[i]}, val = {.type = V_NUM, .n = v[i]};
        fme_arr_set(id, &key, &val);
    }
    give_arr(r, id, wanted);
    return 1;
}
// GetSelfAlt (ThisAlt): the reference the script runs on, whatever it is (GetSelf gives nothing for some)
static int c_getselfalt(const FMECall *c, double *r) {
    uint64_t u = c->this_obj ? FORM_ID(c->this_obj) : 0;
    memcpy(r, &u, 8);
    return 1;
}
// PluginVersion name version: a script's statement of what it needs. Nothing happens when the plugin is there and new
// enough ("nvse": the packed version, 6.4.9 here; the plugins whose commands run natively: JIP LN NVSE 5730,
// JohnnyGuitarNVSE 528, kNVSE 46). Otherwise a message box says so, once per plugin name, and the script stops at this line.
void fme_message_box(const char *text);
static int c_pluginversion(const FMECall *c, double *r) {
    ARGS(3, 0);
    int stop = 0;
    if (na == 2 && a[0].t == T_STR) {
        static char *warned[64];
        static int nwarned;
        const char *name = a[0].s;
        uint32_t need = (uint32_t)to_num(&a[1]);
        int seen = 0;
        for (int i = 0; i < nwarned; i++)
            if (!strcasecmp(warned[i], name)) seen = 1;
        if (!seen) {
            uint32_t s = c->script;
            const char *script_name = s ? fme_form_name(s) : "";
            char msg[700] = "";
            double fme_plugin_version(const char *);
            long have = !strcasecmp(name, "nvse") ? 0x06040090 :
                        !strcasecmp(name, "JIP LN NVSE") ? 5730 : (long)fme_plugin_version(name);
            if (have < 0)
                snprintf(
                    msg, sizeof msg,
                    "A script ('%s') requires the plugin named '%s' but it was not found. Your game will NOT work correctly. Please locate the plugin.",
                    script_name, name);
            else if ((uint32_t)have < need) {
                if (!strcasecmp(name, "nvse"))
                    snprintf(
                        msg, sizeof msg,
                        "A script ('%s') requires xNVSE version >= %u.%u.%u (You have version 6.4.9).\nYour game will NOT work correctly. Please update xNVSE.",
                        script_name, (need >> 24) & 0xff, (need >> 16) & 0xff, (need >> 4) & 0xfff);
                else
                    snprintf(
                        msg, sizeof msg,
                        "A script ('%s') requires the plugin '%s' >= '%u' (You have version %ld).\nYour game will NOT work correctly. Please update the plugin.",
                        script_name, name, need, have);
            }
            if (msg[0]) {
                fme_message_box(msg);
                fx->log("PluginVersion: %s", msg);
                if (nwarned < 64) warned[nwarned++] = strdup(name);
                stop = 1;
            }
        }
    }
    free_args(a, na);
    return !stop;
}
// PrintF file text / PrintDebugF file text (only in debug mode): the text and a line end appended to the file, which is
// named from the game's folder
int fme_debug_mode(void);
static int printf_file(const FMECall *c, double *r, int debug) {
    *r = 0;
    if (debug && !fme_debug_mode()) return 1;
    ARGS(3, 0);
    if (na >= 2 && a[0].t == T_STR && a[1].t == T_STR && a[0].s[0]) {
        char p[1600];
        snprintf(p, sizeof p, "%s/%s", rt_game_dir, a[0].s);
        for (char *q = p; *q; q++)
            if (*q == '\\') *q = '/';
        FILE *f = fopen(p, "a+");
        if (f) {
            fprintf(f, "%s\n", a[1].s);
            fclose(f);
        } else
            fx->log("PrintF: cannot open %s", p);
    }
    DONE;
}
static int c_printf(const FMECall *c, double *r) {
    return printf_file(c, r, 0);
}
static int c_printdebugf(const FMECall *c, double *r) {
    return printf_file(c, r, 1);
}

// SetModelPath path [form] / SetTexturePath path [form]: the form's (or the calling reference's base form's) model or
// texture path; 1 when set. GetRawFormIDString value: the form id held, as 8 hex digits, whether or not a form has
// it. sv_Percentify text: every % doubled. GetFalloutDirectory: the game's folder, ending with a separator (here a
// macOS path with "/"; on Windows a drive path with "\").
uint32_t fme_component(uint32_t form, const char *cls);
static int set_path(const FMECall *c, double *r, const char *cls) {
    ARGS(3, 0);
    if (na > 0) {
        uint32_t f = na == 2       ? (a[1].t == T_FORM && a[1].form ? fx->lookup_form(a[1].form) : 0)
                     : c->this_obj ? rds32(c->this_obj + 0x20)
                                   : 0;
        uint32_t m = f ? fme_component(f, cls) : 0;
        if (m && a[0].t == T_STR) {
            uint32_t g = gstrdup(a[0].s), z[2] = {g, 0};
            fx->call_this(0x004037f0u, m + 4, 2, z);
            gfree(g);
            *r = 1;
        }
    }
    DONE;
}
static int c_setmodelpath(const FMECall *c, double *r) {
    return set_path(c, r, "TESModel");
}
static int c_settexturepath(const FMECall *c, double *r) {
    return set_path(c, r, "TESTexture");
}
static int c_rawformidstring(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    char b[16];
    snprintf(b, sizeof b, "%08X", na == 1 && a[0].t == T_FORM ? a[0].form : 0u);
    give(&x, r, ev_str(b), wanted);
    DONE;
}
static int c_sv_percentify(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    const char *src = na == 1 && a[0].t == T_STR ? a[0].s : "";
    char *o = malloc(strlen(src) * 2 + 1), *w = o;
    for (const char *q = src; *q; q++) {
        if (*q == '%') *w++ = '%';
        *w++ = *q;
    }
    *w = 0;
    give(&x, r, ev_str(o), wanted);
    free(o);
    DONE;
}
static int c_falloutdirectory(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    Ctx x = ctx_of(c);
    char b[1400];
    snprintf(b, sizeof b, "%s/", rt_game_dir);
    give(&x, r, ev_str(b), wanted);
    return 1;
}

// GetDoorSound door mode: the door's open (mode 0) or close sound (TESObjectDOOR, form type 0x1c: +0x78 / +0x7c)
static int c_getdoorsound(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(3, 0);
    uint32_t f = na >= 1 && a[0].t == T_FORM && a[0].form ? fx->lookup_form(a[0].form) : 0;
    if (f && FORM_TYPE(f) == 0x1c) {
        uint32_t snd = rds32(f + (na >= 2 && to_num(&a[1]) != 0 ? 0x7c : 0x78));
        give(&x, r, ev_form(snd ? FORM_ID(snd) : 0), wanted);
    } else if (f && fx->is_console())
        fx->console_print("Form %X is not a TESObjectDOOR", FORM_ID(f));
    DONE;
}

// FireChallenge type count weapon value1 value2 value3: the game's own challenge counter (0x5f5950), which bumps every
// challenge matching what happened; returns what it returns
static int c_firechallenge(const FMECall *c, double *r) {
    ARGS(7, 0);
    if (na == 6) {
        uint32_t w = a[2].t == T_FORM && a[2].form ? fx->lookup_form(a[2].form) : 0;
        uint32_t ca[7] = {
            (uint32_t)(int)to_num(&a[0]), (uint32_t)(int)to_num(&a[1]), 0, w, (uint32_t)(int)to_num(&a[3]),
            (uint32_t)(int)to_num(&a[4]), (uint32_t)(int)to_num(&a[5])};
        *r = fx->call(0x005f5950u, 7, ca);
    }
    DONE;
}

static uint32_t fn_script_id_early(const EV *e) {
    return e->t == T_FORM ? e->form : (uint32_t)(int64_t)to_num(e);
}
// ---- testexpr, MatchesAnyOf, TernaryUDF, ForEachInList, PrintVar (behaviour from xNVSE's source,
// Commands_Scripting.cpp, Commands_Script.cpp, Commands_List.cpp; written here) ----
// testexpr expression: 1 when the expression evaluates without an error (an array element that is not there is an
// error), else 0; nothing is reported.
static int c_testexpr(const FMECall *c, double *r) {
    Ctx x;
    EV a[1];
    memset(a, 0, sizeof a);
    fail_quiet = 1;
    int n = args(c, &x, a, 1, 0);
    fail_quiet = 0;
    if (getenv("FME_TRACE_TESTEXPR")) fx->log("testexpr: n %d type %d err %d", n, n > 0 ? a[0].t : -1, x.err);
    *r = n >= 1 && a[0].t != T_ERR;
    if (n > 0) free_args(a, n);
    return 1;
}
// MatchesAnyOf value candidate...: 1 when a candidate equals the value, compared as the value's own type (numbers
// within a small tolerance, strings without regard to case, forms by id). Arrays are not compared here.
static int c_matchesanyof(const FMECall *c, double *r) {
    ARGS(20, 0);
    for (int i = 1; i < na && !*r; i++) {
        if (a[0].t == T_NUM)
            *r = fabs(a[0].n - to_num(&a[i])) < 0.0001;
        else if (a[0].t == T_STR)
            *r = a[i].t == T_STR && !strcasecmp(a[0].s, a[i].s);
        else if (a[0].t == T_FORM)
            *r = a[i].t == T_FORM && a[0].form == a[i].form;
        else
            break;
    }
    DONE;
}
// TernaryUDF value ifTrue ifFalse: calls one of the two functions (no arguments) and gives back what it returns
static int c_ternaryudf(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(3, 0);
    if (na == 3) {
        int t = a[0].t == T_FORM  ? a[0].form != 0
                : a[0].t == T_STR ? a[0].s[0] != 0
                : a[0].t == T_ARR ? a[0].arr != 0
                                  : to_num(&a[0]) != 0;
        uint32_t fn = fn_script_id_early(&a[t ? 1 : 2]);
        if (fn) {
            next_invoker = c->script;
            give(&x, r, call_script(fn, NULL, 0, c->this_obj, c->containing_obj), wanted);
        }
    }
    DONE;
}
// ForEachInList list function: the function called once for each form in the form list, the form as its argument;
// 1 when the arguments were a form list and a script
static int c_foreachinlist(const FMECall *c, double *r) {
    FMEArg a[2];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->extract_args(c, a, 2)) return 1;
    uint32_t l = a[0].u, f = a[1].u;
    if (!l || !f || FORM_TYPE(l) != 0x55 || FORM_TYPE(f) != FT_SCPT) return 1;
    uint32_t ids[1024];
    int n = 0;
    for (uint32_t m = l + 0x18; m && n < 1024; m = rds32(m + 4))
        if (rds32(m)) ids[n++] = FORM_ID(rds32(m));
    for (int i = 0; i < n; i++) {
        EV arg = ev_form(ids[i]);
        next_invoker = c->script;
        EV res = call_script(FORM_ID(f), &arg, 1, c->this_obj, c->containing_obj);
        ev_free(&res);
    }
    *r = 1;
    return 1;
}
// PrintVar variable... (DebugPrintVar: only in debug mode): one console line per variable, "name: value". A number
// as %g, a string in quotes, an array as [a, b] / [key: value], a form as [id: X, edid: "..", name: ".."].
const char *fme_edid_of(uint32_t id);
static void repr_form(uint32_t id, char *o, size_t n) {
    uint32_t f = id ? fx->lookup_form(id) : 0;
    if (!f) {
        snprintf(o, n, "null");
        return;
    }
    snprintf(o, n, "[id: %X, edid: \"%s\", name: \"%s\"]", id, fme_edid_of(id), fme_form_name(f));
}
static void repr_arr(uint32_t id, char *o, size_t n, int depth) {
    Arr *ar = fme_arr(id);
    if (!ar || depth > 6) {
        snprintf(o, n, "invalid array");
        return;
    }
    size_t w = 0;
    w += (size_t)snprintf(o + w, n - w, "[");
    for (uint32_t i = 0; i < ar->n && w + 8 < n; i++) {
        char v[600];
        const Val *e = &ar->el[i].v;
        switch (e->type) {
        case V_NUM: snprintf(v, sizeof v, "%g", e->n); break;
        case V_FORM: repr_form(e->form, v, sizeof v); break;
        case V_STR: snprintf(v, sizeof v, "\"%s\"", e->s); break;
        case V_ARR: repr_arr(e->arr, v, sizeof v, depth + 1); break;
        default: snprintf(v, sizeof v, "invalid");
        }
        if (ar->kind == ARR_MAP)
            w += (size_t)snprintf(o + w, n - w, "%f: ", ar->el[i].key.n);
        else if (ar->kind == ARR_STRINGMAP)
            w += (size_t)snprintf(o + w, n - w, "\"%s\": ", ar->el[i].key.s);
        w += (size_t)snprintf(o + w, n - w, "%s%s", v, i + 1 < ar->n ? ", " : "");
        if (w >= n) w = n - 1;
    }
    snprintf(o + (w < n ? w : n - 1), n - (w < n ? w : n - 1), "]");
}
static const char *var_name(const FMECall *c, uint32_t var) {
    uint32_t idx = rds32(var);
    if (!c->script) return "";
    for (uint32_t m = c->script + 0x4c; m; m = rds32(m + 4)) {
        uint32_t vi = rds32(m);
        if (vi && rds32(vi) == idx) {
            const char *nm = gp(rds32(vi + 0x18));
            return nm ? nm : "";
        }
    }
    return "";
}
static int c_printvar(const FMECall *c, double *r) {
    Ctx x;
    EV a[20];
    memset(a, 0, sizeof a);
    *r = 0;
    int na = args(c, &x, a, 20, 0xFFFFF);
    if (na < 0) return 1;
    for (int i = 0; i < na && a[0].t == T_VAR; i++) {
        char v[2048] = "";
        if (a[i].t != T_VAR) break;
        double d = rdsd(a[i].var + 8);
        if (a[i].vt == 2) {
            const char *s = fme_str_get((uint32_t)d);
            snprintf(v, sizeof v, "\"%s\"", s ? s : "");
        } else if (a[i].vt == 3) {
            if (fme_arr((uint32_t)d))
                repr_arr((uint32_t)d, v, sizeof v, 0);
            else
                snprintf(v, sizeof v, "uninitialized or invalid array");
        } else if (a[i].vt == 4) {
            uint32_t id = rds32(a[i].var + 8);
            if (fx->lookup_form(id))
                repr_form(id, v, sizeof v);
            else
                snprintf(v, sizeof v, "invalid form");
        } else
            snprintf(v, sizeof v, "%g", d);
        fx->console_print("%s: %s", var_name(c, a[i].var), v);
    }
    free_args(a, na);
    return 1;
}
int fme_debug_mode(void);
static int c_debugprintvar(const FMECall *c, double *r) {
    if (fme_debug_mode()) return c_printvar(c, r);
    Ctx x;
    EV a[20];
    memset(a, 0, sizeof a);
    *r = 0;
    int na = args(c, &x, a, 20, 0xFFFFF);
    if (na > 0) free_args(a, na);
    return 1;
}
// ListGetSaveBakedObjectCount list: how many forms scripts added to the form list (+0x20). GetNumLevSaveBakedItems
// list: the same for a leveled list (the game's leveled-list part of the form, 0x487be0; its script-added list +0x14).
static int c_listsavebaked(const FMECall *c, double *r) {
    FMEArg a[1];
    memset(a, 0, sizeof a);
    *r = 0;
    if (fx->extract_args(c, a, 1) && a[0].u && FORM_TYPE(a[0].u) == 0x55) *r = rds32(a[0].u + 0x20);
    if (fx->is_console()) fx->console_print("ListGetSaveBakedObjectCount >> %f", *r);
    return 1;
}
static int c_levsavebaked(const FMECall *c, double *r) {
    FMEArg a[1];
    memset(a, 0, sizeof a);
    *r = 0;
    if (fx->extract_args(c, a, 1) && a[0].u) {
        uint32_t f = a[0].u, ll = fx->call(0x00487be0u, 1, &f);
        int n = 0;
        if (ll)
            for (uint32_t m = ll + 0x14; m; m = rds32(m + 4))
                if (rds32(m)) n++;
        *r = n;
    }
    if (fx->is_console()) fx->console_print("GetNumLevSaveBakedItems >> %f", *r);
    return 1;
}
// Get / HasConsoleOutputFilename: the file the console is logging to (the scof command): ConsoleManager +0x810
static uint32_t console_mgr(void) {
    uint32_t one = 1;
    return fx->call(0x0071b160u, 1, &one);
}
static int c_consoleoutfile(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    Ctx x = ctx_of(c);
    uint32_t cm = console_mgr();
    const char *s = cm ? gp(cm + 0x810) : NULL;
    give(&x, r, ev_str(s ? s : ""), wanted);
    return 1;
}
static int c_hasconsoleoutfile(const FMECall *c, double *r) {
    (void)c;
    uint32_t cm = console_mgr();
    *r = cm && rds8(cm + 0x810) != 0;
    return 1;
}

// NVSE's delayed calls (behaviour from xNVSE's source, Commands_Script.cpp / Hooks_Gameplay.cpp; written here):
//   CallAfterSeconds seconds fn [mode] [args]   fn once, when the time is up
//   CallAfterFrames  frames  fn [mode] [args]   fn once, after that many frames
//   CallForSeconds   seconds fn [mode] [args]   fn every frame until the time is up
//   CallWhile        fn cond [flags] [args]     every frame: cond; true -> fn, false -> ends
//   CallWhen         fn cond [flags] [args]     every frame: cond; true -> fn and ends
//   CallWhilePerSeconds interval fn cond [flags] [args]   as CallWhile, but only once per interval
// mode (the first three): 0 the clock stands still in menus, 1 it runs in menus too, 2 as 1 but it stands still while
// the game is paused (start/pause menu or console open). A stopped clock does not stop CallForSeconds from calling:
// NVSE only pushes the end time back and then still calls, so the same is done here.
// flags (the last three): 1 pass the arguments to fn, 2 pass them to cond, 4 not in menus, 8 not in game mode,
// 16 not while paused. Each returns 1 when the call was taken. Each frame they run in NVSE's order: While, When,
// AfterSeconds, ForSeconds, WhilePerSeconds, AfterFrames. Called from the frame hook (fme_delayed_frame).
enum { D_AFTER, D_FRAMES, D_FOR, D_WHILE, D_WHEN, D_PERSEC };
static int is_script_id(uint32_t id) {
    uint32_t l;
    return script_of(id, &l) != 0;
}   // a script form or a lambda
typedef struct {
    double left, interval;
    int kind, flags, na;
    uint32_t script, cond, this_id;
    EV args[15];
} Delayed;
static Delayed delayed[256];
static int ndelayed;
static uint32_t fn_script_id(const EV *e) {
    return e->t == T_FORM ? e->form : (uint32_t)(int64_t)to_num(e);
}
static Delayed *delayed_new(int kind, uint32_t this_obj) {
    if (ndelayed >= 256) return NULL;
    Delayed *d = &delayed[ndelayed++];
    memset(d, 0, sizeof *d);
    d->kind = kind;
    d->this_id = this_obj ? rds32(this_obj + 0xc) : 0;
    return d;
}
static int call_later(const FMECall *c, double *r, int kind) {   // time fn [mode] [args]
    ARGS(18, 0);
    uint32_t fn = na >= 2 ? fn_script_id(&a[1]) : 0;
    Delayed *d = fn && is_script_id(fn) ? delayed_new(kind, c->this_obj) : NULL;
    if (d) {
        d->left = to_num(&a[0]);
        d->script = fn;
        d->flags = na > 2 ? (int)to_num(&a[2]) : 0;
        for (int i = 3; i < na && d->na < 15; i++)
            d->args[d->na++] = ev_dup(&a[i]);
        *r = 1;
        if (getenv("FME_ECHO_LOG"))
            fx->log("call later: kind %d, %g, script %08X, mode %d, %d arguments", kind, d->left, d->script, d->flags,
                    d->na);
    }
    DONE;
}
static int call_while(const FMECall *c, double *r, int kind) {   // [interval] fn cond [flags] [args]
    ARGS(19, 0);
    int o = kind == D_PERSEC ? 1 : 0;
    uint32_t fn = na >= o + 2 ? fn_script_id(&a[o]) : 0, cond = na >= o + 2 ? fn_script_id(&a[o + 1]) : 0;
    Delayed *d = fn && cond && is_script_id(fn) && is_script_id(cond) ? delayed_new(kind, c->this_obj) : NULL;
    if (d) {
        d->interval = o ? (double)(float)to_num(&a[0]) : 0;
        d->script = fn;
        d->cond = cond;
        d->flags = na > o + 2 ? (int)to_num(&a[o + 2]) : 0;
        for (int i = o + 3; i < na && d->na < 15; i++)
            d->args[d->na++] = ev_dup(&a[i]);
        *r = 1;
    }
    DONE;
}
static int c_callafterseconds(const FMECall *c, double *r) {
    return call_later(c, r, D_AFTER);
}
static int c_callafterframes(const FMECall *c, double *r) {
    return call_later(c, r, D_FRAMES);
}
static int c_callforseconds(const FMECall *c, double *r) {
    return call_later(c, r, D_FOR);
}
static int c_callwhile(const FMECall *c, double *r) {
    return call_while(c, r, D_WHILE);
}
static int c_callwhen(const FMECall *c, double *r) {
    return call_while(c, r, D_WHEN);
}
static int c_callwhileperseconds(const FMECall *c, double *r) {
    return call_while(c, r, D_PERSEC);
}
// the deprecated forms, with plain parameters: (seconds, function, [run in menus]) and (function, condition)
static int call_later_old(const FMECall *c, double *r, int kind) {
    FMEArg a[3];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->extract_args(c, a, 3)) return 1;
    uint32_t f = a[1].u;
    Delayed *d = f && FORM_TYPE(f) == FT_SCPT ? delayed_new(kind, c->this_obj) : NULL;
    if (!d) return 1;
    d->left = a[0].f;
    d->script = FORM_ID(f);
    d->flags = a[2].type != FME_PARAM_ABSENT && a[2].u ? 1 : 0;
    *r = 1;
    return 1;
}
static int call_while_old(const FMECall *c, double *r, int kind) {
    FMEArg a[2];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->extract_args(c, a, 2)) return 1;
    uint32_t f = a[0].u, q = a[1].u;
    if (!f || !q || FORM_TYPE(f) != FT_SCPT || FORM_TYPE(q) != FT_SCPT) return 1;
    Delayed *d = delayed_new(kind, c->this_obj);
    if (!d) return 1;
    d->script = FORM_ID(f);
    d->cond = FORM_ID(q);
    *r = 1;
    return 1;
}
static int c_callafterseconds_old(const FMECall *c, double *r) {
    return call_later_old(c, r, D_AFTER);
}
static int c_callforseconds_old(const FMECall *c, double *r) {
    return call_later_old(c, r, D_FOR);
}
static int c_callwhile_old(const FMECall *c, double *r) {
    return call_while_old(c, r, D_WHILE);
}
static int c_callwhen_old(const FMECall *c, double *r) {
    return call_while_old(c, r, D_WHEN);
}

static int delayed_truth(Delayed *d, uint32_t script, int with_args) {
    EV r = call_script(script, with_args ? d->args : NULL, with_args ? d->na : 0,
                       d->this_id ? fx->lookup_form(d->this_id) : 0, 0);
    int t = r.t == T_FORM ? r.form != 0 : r.t == T_STR ? 1 : to_num(&r) != 0;
    ev_free(&r);
    return t;
}
static void delayed_call(Delayed *d, int with_args) {
    EV r = call_script(d->script, with_args ? d->args : NULL, with_args ? d->na : 0,
                       d->this_id ? fx->lookup_form(d->this_id) : 0, 0);
    ev_free(&r);
}
// one kind's entries for this frame. An entry may add entries while it runs (they are appended and wait for the next
// frame); entries are removed by marking, and the list is packed afterwards.
static void delayed_pass(int kind, double seconds, int menu, int paused) {
    int n0 = ndelayed;
    for (int i = 0; i < n0; i++) {
        if (delayed[i].kind != kind) continue;
        Delayed d = delayed[i];
        int end = 0;
        if (kind == D_AFTER || kind == D_FRAMES || kind == D_FOR) {
            int runs = !((menu && d.flags == 0) || (paused && d.flags >= 2));
            if (kind == D_FRAMES) {
                if (!runs) continue;
                delayed[i].left = d.left -= 1;
                if (d.left <= 0) {
                    delayed_call(&d, 1);
                    end = 1;
                }
            } else {
                if (runs) delayed[i].left = d.left -= seconds;
                if (kind == D_AFTER) {
                    if (d.left <= 0) {
                        delayed_call(&d, 1);
                        end = 1;
                    }
                } else if (d.left > 0)
                    delayed_call(&d, 1);
                else
                    end = 1;
            }
        } else {
            int runs = !((menu && (d.flags & 4)) || (!menu && (d.flags & 8)) || (paused && (d.flags & 16)));
            if (!runs) continue;
            if (kind == D_PERSEC) {
                delayed[i].left = d.left += seconds;
                if (d.left < d.interval) continue;
            }
            if (delayed_truth(&d, d.cond, d.flags & 2)) {
                delayed_call(&d, d.flags & 1);
                if (kind == D_WHEN)
                    end = 1;
                else if (kind == D_PERSEC)
                    delayed[i].left = 0;
            } else
                end = kind != D_WHEN;
        }
        if (end) {
            for (int k = 0; k < d.na; k++)
                ev_free(&delayed[i].args[k]);
            delayed[i].kind = -1;
        }
    }
    int w = 0;
    for (int i = 0; i < ndelayed; i++)
        if (delayed[i].kind >= 0) delayed[w++] = delayed[i];
    ndelayed = w;
}
void fme_delayed_frame(double seconds, int menu) {
    if (!ndelayed) return;
    uint32_t one = 1, con = fx->call(0x0071b160u, 1, &one);   // ConsoleManager; open when the byte at +0x38 is above 0
    int paused = rds32(0x011daac0u) != 0 || (con && (int8_t)rds8(con + 0x38) > 0);
    static const int order[6] = {D_WHILE, D_WHEN, D_AFTER, D_FOR, D_PERSEC, D_FRAMES};
    for (int k = 0; k < 6; k++)
        delayed_pass(order[k], seconds, menu, paused);
}
static void fme_delayed_clear(void) {
    for (int i = 0; i < ndelayed; i++)
        for (int k = 0; k < delayed[i].na; k++)
            ev_free(&delayed[i].args[k]);
    ndelayed = 0;
}

// ---- arrays with functions (xNVSE's ar_Filter family), as seen on Windows ----
// The function gets each element wrapped in an array of its own, [value]: scripts read it with *x or x[0].
// A comparator gets two such arrays and answers "the first goes before the second".
static EV val_ev(const Val *v) {
    return v->type == V_NUM    ? ev_num(v->n)
           : v->type == V_FORM ? ev_form(v->form)
           : v->type == V_STR  ? ev_str(v->s)
           : v->type == V_ARR  ? ev_arr(v->arr)
                               : ev_num(0);
}
static uint32_t fn_id(const EV *f) {
    return f->t == T_FORM ? f->form : (uint32_t)(int64_t)to_num(f);
}
static EV call_boxed(const FMECall *c, Ctx *x, const EV *fn, const Val *v1, const Val *v2) {
    EV a[2];
    int n = 0;
    uint32_t boxes[2] = {0, 0};
    for (const Val *v = v1; v; v = (v == v1 ? v2 : NULL)) {
        boxes[n] = fme_arr_new(ARR_ARRAY, x->mod);
        fme_arr_push(boxes[n], v);
        a[n] = ev_arr(boxes[n]);
        n++;
    }
    next_invoker = c->script;
    EV r = call_script(fn_id(fn), a, n, c->this_obj, c->containing_obj);
    for (int i = 0; i < n; i++)
        fme_arr_destroy(boxes[i]);
    return r;
}
static int truth_free(EV r) {
    int t = truth(&r);
    ev_free(&r);
    return t;
}
enum { AF_FILTER, AF_MAPTO, AF_ANY, AF_ALL, AF_COUNTWHERE, AF_FINDWHERE, AF_FOREACH };
static int ar_fn(const FMECall *c, double *r, int what) {
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    Arr *src = na == 2 ? arr_of(&a[0]) : NULL;
    uint32_t out = what == AF_FILTER || what == AF_MAPTO
                       ? fme_arr_new(what == AF_FILTER && src ? src->kind : ARR_ARRAY, x.mod)
                       : 0;
    double count = 0;
    int any = 0, all = 1, found = 0;
    EV hit = ev_num(0);
    uint32_t n = src ? src->n : 0;
    Val *vals = malloc(sizeof *vals * (n ? n : 1)), *keys = malloc(sizeof *keys * (n ? n : 1));
    for (uint32_t i = 0; i < n; i++) {
        vals[i] = src->el[i].v;
        keys[i] = src->el[i].key;
        if (vals[i].type == V_STR) vals[i].s = strdup(vals[i].s);
        if (keys[i].type == V_STR) keys[i].s = strdup(keys[i].s);
    }
    for (uint32_t i = 0; i < n && !found; i++) {
        EV res;
        if (what ==
            AF_FOREACH) {   // ar_ForEach hands over what a ForEach loop does: a string map with "key" and "value"
            uint32_t m = fme_arr_new(ARR_STRINGMAP, x.mod);
            Val k = {.type = V_STR, .s = (char *)"key"};
            fme_arr_set(m, &k, &keys[i]);
            k.s = (char *)"value";
            fme_arr_set(m, &k, &vals[i]);
            EV it = ev_arr(m);
            res = call_script(fn_id(&a[1]), &it, 1, c->this_obj, c->containing_obj);
            fme_arr_destroy(m);
            ev_free(&res);
            continue;
        }
        res = call_boxed(c, &x, &a[1], &vals[i], NULL);
        if (what == AF_MAPTO) {
            Val v = to_val(&res);
            fme_arr_push(out, &v);
            ev_free(&res);
            continue;
        }
        int t = truth_free(res);
        if (what == AF_FILTER && t) {
            if (fme_arr(out)->kind == ARR_ARRAY)
                fme_arr_push(out, &vals[i]);
            else
                fme_arr_set(out, &keys[i], &vals[i]);
        }
        if (t) {
            any = 1;
            count++;
            if (what == AF_FINDWHERE) {
                hit = val_ev(&vals[i]);
                found = 1;
            }
        } else
            all = 0;
        if (what == AF_ANY && t) break;
        if (what == AF_ALL && !t) break;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (vals[i].type == V_STR) free(vals[i].s);
        if (keys[i].type == V_STR) free(keys[i].s);
    }
    free(vals);
    free(keys);
    if (what == AF_FINDWHERE) {
        free_args(a, na);
        give(&x, r, hit, wanted);
        return 1;
    }
    *r = out ? out : what == AF_ANY ? any : what == AF_ALL ? (n ? all : 1) : what == AF_COUNTWHERE ? count : 0;
    DONE;
}
static int c_ar_filter(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_FILTER);
}
static int c_ar_mapto(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_MAPTO);
}
static int c_ar_any(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_ANY);
}
static int c_ar_all(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_ALL);
}
static int c_ar_countwhere(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_COUNTWHERE);
}
static int c_ar_findwhere(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_FINDWHERE);
}
static int c_ar_foreach2(const FMECall *c, double *r) {
    return ar_fn(c, r, AF_FOREACH);
}
static int val_same(const Val *v, const EV *e) {
    return v->type == V_NUM    ? e->t == T_NUM && v->n == e->n
           : v->type == V_FORM ? e->t == T_FORM && v->form == e->form
           : v->type == V_STR  ? e->t == T_STR && !strcasecmp(v->s, e->s)
           : v->type == V_ARR  ? e->t == T_ARR && v->arr == e->arr
                               : 0;
}
static int c_ar_count(const FMECall *c, double *r) {
    ARGS(2, 0);
    Arr *ar = na == 2 ? arr_of(&a[0]) : NULL;
    for (uint32_t i = 0; ar && i < ar->n; i++)
        *r += val_same(&ar->el[i].v, &a[1]);
    DONE;
}
static int c_ar_exists(const FMECall *c, double *r) {
    ARGS(2, 0);
    Arr *ar = na == 2 ? arr_of(&a[0]) : NULL;
    for (uint32_t i = 0; ar && i < ar->n && !*r; i++)
        *r = val_same(&ar->el[i].v, &a[1]);
    DONE;
}   // a value, not a key
static int c_ar_getnth(const FMECall *c, double *r) {
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    Arr *ar = na == 2 ? arr_of(&a[0]) : NULL;
    double i = na == 2 ? to_num(&a[1]) : -1;
    EV v = ar && i >= 0 && i < ar->n ? val_ev(&ar->el[(uint32_t)i].v) : ev_num(0);
    free_args(a, na);
    give(&x, r, v, wanted);
    return 1;
}
static int c_ar_generate(const FMECall *c, double *r) {
    ARGS(2, 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    double n = na == 2 ? to_num(&a[0]) : 0;
    for (double i = 0; i < n && i < 100000; i++) {
        EV res = call_script(fn_id(&a[1]), NULL, 0, c->this_obj, c->containing_obj);
        Val v = to_val(&res);
        fme_arr_push(id, &v);
        ev_free(&res);
    }
    DONE;
}
static int c_ar_init(const FMECall *c, double *r) {
    ARGS(2, 0);
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    double n = na == 2 ? to_num(&a[0]) : 0;
    for (double i = 0; i < n && i < 100000; i++) {
        Val v = to_val(&a[1]);
        fme_arr_push(id, &v);
    }
    DONE;
}
static int c_ar_unique(const FMECall *c, double *r) {
    ARGS(1, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    for (uint32_t i = 0; ar && i < ar->n; i++) {
        EV e = val_ev(&ar->el[i].v);
        Arr *o = fme_arr(id);
        int dup = 0;
        for (uint32_t k = 0; k < o->n && !dup; k++)
            dup = val_same(&o->el[k].v, &e);
        if (!dup) fme_arr_push(id, &ar->el[i].v);
        ev_free(&e);
        ar = arr_of(&a[0]);
    }
    DONE;
}
static int c_ar_cat(const FMECall *c,
                    double *r) {   // the second array's elements added to the end of the first; nothing returned
    ARGS(2, 0);
    Arr *dst = na == 2 ? arr_of(&a[0]) : NULL, *src = na == 2 ? arr_of(&a[1]) : NULL;
    if (dst && src && dst->kind == ARR_ARRAY) {
        uint32_t n = src->n;
        for (uint32_t i = 0; i < n; i++) {
            Val v = fme_arr(a[1].arr)->el[i].v;
            if (v.type == V_STR) v.s = strdup(v.s);
            fme_arr_push(a[0].arr, &v);
            if (v.type == V_STR) free(v.s);
        }
    }
    DONE;
}
static int c_ar_deepequals(const FMECall *c, double *r) {
    ARGS(2, 0);
    *r = na == 2 && a[0].t == T_ARR && a[1].t == T_ARR && arr_equal(a[0].arr, a[1].arr);
    DONE;
}
static int c_ar_packed(const FMECall *c, double *r) {
    ARGS(1, 0);
    Arr *ar = na ? arr_of(&a[0]) : NULL;
    *r = ar && ar->kind == ARR_ARRAY;
    DONE;
}
static int ar_step(const FMECall *c, double *r, int dir) {   // ar_Next / ar_Prev array key: the key after / before it
    int wanted = side_want;
    side_want = 0;
    ARGS(2, 0);
    Arr *ar = na == 2 ? arr_of(&a[0]) : NULL;
    EV out = ev_num(-99999);
    if (ar) {
        Val k = to_val(&a[1]);
        int at;
        if (fme_arr_find(ar, &k, &at)) {
            int j = at + dir;
            if (j >= 0 && j < (int)ar->n)
                out = val_ev(&ar->el[j].key);
            else if (ar->kind == ARR_STRINGMAP)
                out = ev_str("");
        }
    }
    free_args(a, na);
    give(&x, r, out, wanted);
    return 1;
}
static int c_ar_next(const FMECall *c, double *r) {
    return ar_step(c, r, 1);
}
static int c_ar_prev(const FMECall *c, double *r) {
    return ar_step(c, r, -1);
}
static int
c_ar_customsort(const FMECall *c,
                double *r) {   // a sorted copy: comparator(a, b) true puts a first; a third argument reverses
    ARGS(3, 0);
    Arr *ar = na >= 2 ? arr_of(&a[0]) : NULL;
    uint32_t id = fme_arr_new(ARR_ARRAY, x.mod);
    *r = id;
    uint32_t n = ar ? ar->n : 0;
    Val *v = malloc(sizeof *v * (n ? n : 1));
    for (uint32_t i = 0; i < n; i++) {
        v[i] = ar->el[i].v;
        if (v[i].type == V_STR) v[i].s = strdup(v[i].s);
    }
    for (uint32_t i = 1; i < n; i++) {   // insertion sort: stable, and the comparator is a script
        Val key = v[i];
        uint32_t j = i;
        while (j > 0 && truth_free(call_boxed(c, &x, &a[1], &key, &v[j - 1]))) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = key;
    }
    int rev = na > 2 && truth(&a[2]);
    for (uint32_t i = 0; i < n; i++) {
        Val *e = &v[rev ? n - 1 - i : i];
        fme_arr_push(id, e);
    }
    for (uint32_t i = 0; i < n; i++)
        if (v[i].type == V_STR) free(v[i].s);
    free(v);
    DONE;
}
// ar_DumpF array "file" [append, default 1]: ar_Dump's lines written to a file named from the game's folder
extern FILE *fme_arr_dump_file;
static int c_ar_dumpf(const FMECall *c, double *r) {
    ARGS(3, 0);
    if (na >= 2 && a[0].t == T_ARR && a[1].t == T_STR && fme_arr(a[0].arr)) {
        int append = na >= 3 ? truth(&a[2]) : 1;
        char p[1600];
        snprintf(p, sizeof p, "%s/%s", rt_game_dir, a[1].s);
        for (char *q = p; *q; q++)
            if (*q == '\\') *q = '/';
        FILE *f = fopen(p, append ? "a+" : "w+");
        if (f) {
            fme_arr_dump_file = f;
            fme_arr_dump(a[0].arr, 0);
            fme_arr_dump_file = NULL;
            fclose(f);
        } else
            fx->log("ar_DumpF: cannot open %s", p);
    }
    DONE;
}
// ValidateRegex "pattern" [stringVar]: 0 when the pattern is a valid regular expression, else which kind of error
// (1 collate, 2 ctype, 3 escape, 4 backref, 5 brack, 6 paren, 7 brace, 8 badbrace, 9 range, 10 space, 11 badrepeat,
// 12 complexity, 13 stack, 14 unknown; -1 when the arguments can't be read), the message put in the variable.
// NVSE asks the C++ library (ECMAScript grammar); here the system's regcomp is asked, so a pattern at the edge of
// one grammar can be judged differently, and the message's wording is the system's.
#include <regex.h>
static int c_validateregex(const FMECall *c, double *r) {
    ARGS(2, 2);
    *r = -1;
    if (na >= 1 && a[0].t == T_STR) {
        int fl = REG_EXTENDED | REG_NOSUB;
#ifdef REG_ENHANCED
        fl |= REG_ENHANCED;
#endif
        regex_t re;
        int e = regcomp(&re, a[0].s, fl);
        if (!e) {
            *r = 0;
            regfree(&re);
        } else {
            *r = e == REG_ECOLLATE  ? 1
                 : e == REG_ECTYPE  ? 2
                 : e == REG_EESCAPE ? 3
                 : e == REG_ESUBREG ? 4
                 : e == REG_EBRACK  ? 5
                 : e == REG_EPAREN  ? 6
                 : e == REG_EBRACE  ? 7
                 : e == REG_BADBR   ? 8
                 : e == REG_ERANGE  ? 9
                 : e == REG_ESPACE  ? 10
                 : e == REG_BADRPT  ? 11
                                    : 14;
            if (na >= 2 && a[1].t == T_VAR && a[1].vt == 2) {
                char msg[256];
                regerror(e, &re, msg, sizeof msg);
                uint32_t id = (uint32_t)rdsd(a[1].var + 8);
                if (id && fme_str_get(id))
                    fme_str_set(id, msg);
                else
                    wrsd(a[1].var + 8, (double)fme_str_new(msg, x.mod));
            }
        }
    }
    DONE;
}
// CreateFormList ["editor id"] [array of forms]: a new, empty form list for this session. As NVSE's code leaves it,
// the array's forms end up in reverse order (each is put in at the front).
void fme_edid_set(const char *s, uint32_t id);
static int c_createformlist(const FMECall *c, double *r) {
    ARGS(2, 0);
    uint32_t l = fx->alloc(0x24);
    if (!l) {
        DONE;
    }
    memset(fx->g2h(l), 0, 0x24);
    fx->call_this(0x0058f9d0u, l, 0, NULL);
    uint32_t id = rds32(l + 0xc);
    memcpy(r, &id, 4);
    if (na >= 1 && a[0].t == T_STR && a[0].s[0] && id) fme_edid_set(a[0].s, id);
    Arr *ar = na >= 2 ? arr_of(&a[1]) : NULL;
    uint32_t tail = l + 0x18;   // the list's nodes: {form, next}, the first one inside the form list; kept in order
    for (uint32_t i = 0; ar && i < ar->n; i++) {
        const Val *e = &ar->el[i].v;
        uint32_t f = e->type == V_FORM ? fx->lookup_form(e->form) : 0;
        if (!f) continue;
        if (rds32(tail)) {
            uint32_t nn = fx->alloc(8);
            if (!nn) break;
            wrs32(nn + 4, 0);
            wrs32(tail + 4, nn);
            tail = nn;
        }
        wrs32(tail, f);
    }
    DONE;
}
// kNVSE's SetAnimTextKeys "path" [times] [values] [first person]: its arguments are NVSE expressions; the keys are
// put on the sequence in fme_knvse.c
int fme_knvse_set_text_keys(uint32_t ref, const char *path, int n, const float *t, const char *const *s, int pov);
int fme_knvse_setanimtextkeys(const FMECall *c, double *r) {
    ARGS(4, 0);
    Arr *ta = na >= 3 ? arr_of(&a[1]) : NULL, *va = na >= 3 ? arr_of(&a[2]) : NULL;
    if (!ta || !va || a[0].t != T_STR || ta->n != va->n || ta->n > 4096) {
        if (ta && va && ta->n != va->n) fx->log("SetAnimTextKeys: text key times and values arrays must be the same size");
        DONE;
    }
    int n = (int)ta->n;
    float *t = calloc((size_t)n + 1, sizeof *t);
    const char **sv = calloc((size_t)n + 1, sizeof *sv);
    for (int i = 0; i < n; i++) {
        t[i] = ta->el[i].v.type == V_NUM ? (float)ta->el[i].v.n : 0.0f;
        sv[i] = va->el[i].v.type == V_STR && va->el[i].v.s ? va->el[i].v.s : "";
    }
    int pov = na >= 4 && a[3].t == T_NUM ? (int)a[3].n : -1;
    *r = fme_knvse_set_text_keys(c->this_obj, a[0].s, n, t, sv, pov);
    free(t);
    free(sv);
    DONE;
}
static int c_sv_trim(const FMECall *c, double *r) {   // sv_Trim stringVar: spaces taken off both ends, in place
    ARGS(1, 1);
    if (na && a[0].t == T_VAR && a[0].vt == 2) {
        uint32_t id = (uint32_t)rdsd(a[0].var + 8);
        const char *s0 = fme_str_get(id);
        if (s0) {
            char *t = strdup(s0), *b = t;
            while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n')
                b++;
            size_t l = strlen(b);
            while (l && (b[l - 1] == ' ' || b[l - 1] == '\t' || b[l - 1] == '\r' || b[l - 1] == '\n'))
                b[--l] = 0;
            fme_str_set(id, b);
            free(t);
            *r = 1;
        }
    }
    DONE;
}

// a function script (Begin Function) by its address: the autorun's @script runs test scripts this way
double fme_run_function_script(uint32_t s) {
    EV r = call_script_s(s, 0, NULL, 0, fx->lookup_form(0x14), 0); /* on the player, as RunBatchScript */
    double v = to_num(&r);
    ev_free(&r);
    return v;
}

// ---- events (NVSE's event manager, as far as written) ----
// SetEventHandler "name" script ["first"::form] ["second"::form] ["priority"::n], RemoveEventHandler the same way.
// An event is either one of the game's own (below: the game marks it on a reference's scripts, and the handlers get
// the reference and the other form of the event) or one that scripts send each other (DispatchEvent "name" [string
// map] [sender]: the handlers get one string map with eventName, eventSender and the sender's entries).
// Handlers run in order of priority, highest first, and in the order they were set within one priority.
// "first" lets a handler run only for that reference, or for references of that base form; "second" only for that
// other form. A form list as either filter stands for a handler per entry.
#include <pthread.h>
enum { PRI_ANY = 0, PRI_DEFAULT = 1, PRI_MAX = 9999, PRI_MIN = -9999 };
enum { NFILTERS = 16 };   // filter 0 and one for each of the 15 arguments an event can have
typedef struct {
    char name[64];      // the event, by its first name when it has two
    uint32_t handler;   // the script's form id
    int priority;
    uint32_t first, second;   // form ids, 0: no filter
    uint32_t seq;             // when it was set
    uint8_t removed;          // taken out while events were being handled: skipped, dropped afterwards
    uint8_t alt;              // set by SetEventHandlerAlt: gone when a save loads
    uint16_t filtered;        // which numbered filters it has (bit n: filter n)
    Val filter[NFILTERS];     // SetEventHandlerAlt's n::value: 0 the calling reference, n the event's nth argument
} Handler;
static Handler handlers[1024];
static int nhandlers, handling;   // handling: events being handled now (the list is not compacted meanwhile)
static uint32_t handler_seq;
static const char *event_stack[32];   // the events being handled, innermost last (GetCurrentEventName)
static int event_depth;

// The game's own events: the mask the game marks on a script's event list (ScriptEventList), NVSE's names.
static const struct {
    const char *name, *alias;
    uint32_t mask;
} game_events[] = {
    {"onadd", NULL, 0x1},
    {"onactorequip", "onequip", 0x2},
    {"ondrop", NULL, 0x4},
    {"onactorunequip", "onunequip", 0x8},
    {"ondeath", NULL, 0x10},
    {"onmurder", NULL, 0x20},
    {"oncombatend", NULL, 0x40},
    {"onhit", NULL, 0x80},
    {"onhitwith", NULL, 0x100},
    {"onpackagestart", NULL, 0x200},
    {"onpackagedone", NULL, 0x400},
    {"onpackagechange", NULL, 0x800},
    {"onload", NULL, 0x1000},
    {"onmagiceffecthit", NULL, 0x2000},
    {"onsell", NULL, 0x4000},
    {"onactivate", NULL, 0x01000000},   // no mark of the game's: NVSE's own number for it (fme_on_activate)
    {"onstartcombat", NULL, 0x8000},
    {"onopen", NULL, 0x10000},
    {"onclose", NULL, 0x20000},
    {"saytodone", NULL, 0x40000},
    {"ongrab", "on0x0080000", 0x80000},
    {"onfire", "on0x00400000", 0x400000},
    {"ontrigger", NULL, 0x10000000},
    {"ontriggerenter", NULL, 0x20000000},
    {"ontriggerleave", NULL, 0x40000000},
    {"onreset", NULL, 0x80000000u},
};
#define NGAME_EVENTS (sizeof game_events / sizeof game_events[0])
// the mark the game uses for one of its events, by NVSE's name or alias ("OnAdd"...); 0 for OnActivate, which has none
uint32_t fme_game_event_mask(const char *name) {
    for (size_t i = 0; name && i < NGAME_EVENTS; i++)
        if (!strcasecmp(name, game_events[i].name) || (game_events[i].alias && !strcasecmp(name, game_events[i].alias)))
            return game_events[i].mask == 0x01000000u ? 0 : game_events[i].mask;
    return 0;
}
// NVSE's other events. OnActivate and the ones below it have no source in the port yet: a handler can be set and is
// listed, and never runs.
static const char *const other_events[] = {
    "ondropitem",
    "exitgame",
    "exittomainmenu",
    "loadgame",
    "savegame",
    "qqq",
    "postloadgame",
    "runtimescripterror",
    "deletegame",
    "renamegame",
    "renamenewgame",
    "newgame",
    "deletegamename",
    "renamegamename",
    "renamenewgamename",
    "preloadgame",
    "nvsetestevent",
    "onapplyimod",
    "onremoveimod",
    "onlockbroken",
    "onlockpicksuccess",
    "onlockpickbroken",
    "onunlock",
    "onterminalhacked",
    "onterminalhackfailed",
    "onrepair",
    "ondisable",
    "onenable",
    "onrefset3d",
    "onrefunset3d",
    "onrefattach",
    "oncellattach",
    "oncelldetach",
    "oncellrefsloaded",
};
#define NOTHER_EVENTS (sizeof other_events / sizeof other_events[0])
static char user_events[256][64];   // events scripts made, lower case, in the order they first got a handler
static int nuser_events;
static int other_event_named(const char *name) {
    for (size_t i = 0; i < NOTHER_EVENTS; i++)
        if (!strcasecmp(other_events[i], name)) return (int)i;
    return -1;
}
static int user_event_named(const char *name) {
    for (int i = 0; i < nuser_events; i++)
        if (!strcasecmp(user_events[i], name)) return i;
    return -1;
}
static uint32_t game_events_in_use;   // masks with a handler: the game's marks of other events are passed by
static int game_event_named(const char *name) {
    for (size_t i = 0; i < NGAME_EVENTS; i++)
        if (!strcasecmp(game_events[i].name, name) || (game_events[i].alias && !strcasecmp(game_events[i].alias, name)))
            return (int)i;
    return -1;
}
// an event's name as the list keeps it: NVSE's own name for it, or the script's in lower case
static const char *event_key(const char *name) {
    int g = game_event_named(name);
    if (g >= 0) return game_events[g].name;
    g = other_event_named(name);
    if (g >= 0) return other_events[g];
    g = user_event_named(name);
    return g >= 0 ? user_events[g] : name;
}
static int event_exists(const char *name) {
    return game_event_named(name) >= 0 || other_event_named(name) >= 0 || user_event_named(name) >= 0;
}
// an event made by scripts (it takes whatever arguments it is sent, and scripts may send it); nvsetestevent is NVSE's
// one own event scripts may send too
static int event_is_users(const char *name) {
    return game_event_named(name) < 0 && other_event_named(name) < 0;
}
static void event_made(const char *name) {
    if (event_exists(name) || nuser_events >= 256) return;
    char *d = user_events[nuser_events++];
    snprintf(d, 64, "%s", name);
    for (; *d; d++)
        *d = (char)tolower((unsigned char)*d);
}
static void filter_free(Handler *h) {
    for (int i = 0; i < NFILTERS; i++)
        if ((h->filtered >> i) & 1) fme_val_free(&h->filter[i]);
    h->filtered = 0;
}
static Val val_copy(const Val *v) {
    Val c = *v;
    if (v->type == V_STR) c.s = strdup(v->s ? v->s : "");
    return c;
}
static void handlers_changed(void) {
    if (!handling) {
        int n = 0;
        for (int i = 0; i < nhandlers; i++)
            if (!handlers[i].removed)
                handlers[n++] = handlers[i];
            else
                filter_free(&handlers[i]);
        nhandlers = n;
    }
    game_events_in_use = 0;
    for (int i = 0; i < nhandlers; i++) {
        int g = handlers[i].removed ? -1 : game_event_named(handlers[i].name);
        if (g >= 0) game_events_in_use |= game_events[g].mask;
    }
}

enum { FT_FORM_LIST = 85 };
#define LIST_FIRST_NODE(list) ((list) + 0x18)   // BGSListForm: a list of forms, node {form, next}
static int is_form_list(uint32_t id) {
    uint32_t f = id ? fx->lookup_form(id) : 0;
    return f && FORM_TYPE(f) == FT_FORM_LIST;
}

// What a SetEventHandler / SetEventHandlerAlt / RemoveEventHandler call describes. 0: the arguments don't make a
// handler. Named filters ("first", "second") are SetEventHandler's and numbered ones SetEventHandlerAlt's;
// RemoveEventHandler takes both. A numbered filter's value is a number, a form, a string or an array.
static int handler_args(const EV *a, int na, Handler *h, int priority, int named, int numbered) {
    memset(h, 0, sizeof *h);
    if (na < 2 || a[0].t != T_STR || a[1].t != T_FORM || !a[1].form) return 0;
    snprintf(h->name, sizeof h->name, "%s", event_key(a[0].s));
    h->handler = a[1].form;
    h->priority = priority;
    for (int i = 2; i < na; i++) {
        if (a[i].t != T_PAIR || !a[i].a || !a[i].b) continue;
        const EV *key = a[i].a, *v = a[i].b;
        if (key->t == T_STR) {
            if (!strcasecmp(key->s, "priority")) {
                h->priority = (int)to_num(v);
                continue;
            }
            if (!named) {   // "String filter keys are not allowed for this function"
                filter_free(h);
                return 0;
            }
            if (!strcasecmp(key->s, "ref") || !strcasecmp(key->s, "first"))
                h->first = v->t == T_FORM ? v->form : 0;
            else if (!strcasecmp(key->s, "object") || !strcasecmp(key->s, "second"))
                h->second = v->t == T_FORM ? v->form : 0;
            continue;   // any other name: NVSE reports it and carries on
        }
        if (!numbered) continue;   // "Int filter keys are not allowed for this function": reported, carried on
        int index = (int)to_num(key);
        if (index < 0 || index >= NFILTERS) {
            filter_free(h);
            return 0;
        }
        if ((h->filtered >> index) & 1) continue;   // the same index twice: the first stays
        Val f = to_val(v);
        if (f.type == V_NONE) continue;
        h->filter[index] = val_copy(&f);
        h->filtered |= (uint16_t)(1u << index);
    }
    return 1;
}
static int vals_same(const Val *x, const Val *y) {
    if (x->type != y->type) return 0;
    switch (x->type) {
    case V_NUM: return x->n == y->n;
    case V_FORM: return x->form == y->form;
    case V_STR: return !strcasecmp(x->s ? x->s : "", y->s ? y->s : "");
    case V_ARR: return x->arr == y->arr;
    }
    return 1;
}
static int filters_same(const Handler *x, const Handler *y) {
    if (x->filtered != y->filtered) return 0;
    for (int i = 0; i < NFILTERS; i++)
        if (((x->filtered >> i) & 1) && !vals_same(&x->filter[i], &y->filter[i])) return 0;
    return 1;
}
static int handler_same(const Handler *x, const Handler *y) {
    return x->handler == y->handler && x->first == y->first && x->second == y->second &&
           !strcasecmp(x->name, y->name) && filters_same(x, y);
}
static int handler_add(const Handler *h, int level);
static int handler_remove(const Handler *h, int level);
// a form list as a filter: the same done for each of its forms
static int for_each_in_list(const Handler *h, int second, int level, int (*each)(const Handler *, int)) {
    uint32_t list = fx->lookup_form(second ? h->second : h->first);
    int n = 0;
    for (uint32_t node = list ? LIST_FIRST_NODE(list) : 0; node; node = rds32(node + 4)) {
        uint32_t f = rds32(node);
        if (!f) continue;
        Handler one = *h;   // (its numbered filters stay h's: each() copies what it keeps)
        *(second ? &one.second : &one.first) = FORM_ID(f);
        n += each(&one, level + 1);
    }
    return n > 0;
}
static int handler_add(const Handler *h, int level) {
    if (level < 100 && is_form_list(h->first)) return for_each_in_list(h, 0, level, handler_add);
    if (level < 100 && is_form_list(h->second)) return for_each_in_list(h, 1, level, handler_add);
    for (int i = 0; i < nhandlers; i++)
        if (handlers[i].priority == h->priority && handler_same(&handlers[i], h)) {
            if (!handlers[i].removed) return 0;   // there already
            handlers[i].removed = 0;
            handlers_changed();
            return 1;
        }
    if (nhandlers >= (int)(sizeof handlers / sizeof handlers[0])) return 0;
    event_made(h->name);
    Handler *n = &handlers[nhandlers++];
    *n = *h;
    snprintf(n->name, sizeof n->name, "%s", event_key(h->name));
    for (int i = 0; i < NFILTERS; i++)
        if ((h->filtered >> i) & 1) n->filter[i] = val_copy(&h->filter[i]);
    n->seq = ++handler_seq;
    handlers_changed();
    return 1;
}
// a description's numbered filters cover a handler's when the handler has each of them with the same value (NVSE also
// looks inside array filters here; an array filter is covered only by the same array)
static int filters_cover(const Handler *h, const Handler *x) {
    for (int i = 0; i < NFILTERS; i++)
        if (((h->filtered >> i) & 1) && (!((x->filtered >> i) & 1) || !vals_same(&h->filter[i], &x->filter[i])))
            return 0;
    return 1;
}
// every handler the description covers: the script, and the filters it names (a handler with more filters is covered
// by a description with fewer), at that priority or at any when none is given
static int handler_remove(const Handler *h, int level) {
    if (level < 100 && is_form_list(h->first)) return for_each_in_list(h, 0, level, handler_remove);
    if (level < 100 && is_form_list(h->second)) return for_each_in_list(h, 1, level, handler_remove);
    int n = 0;
    for (int i = 0; i < nhandlers; i++) {
        Handler *x = &handlers[i];
        if (x->removed || x->handler != h->handler || strcasecmp(x->name, h->name)) continue;
        if (h->priority != PRI_ANY && x->priority != h->priority) continue;
        if ((h->first && h->first != x->first) || (h->second && h->second != x->second)) continue;
        if (!filters_cover(h, x)) continue;
        x->removed = 1;
        n++;
    }
    if (n) handlers_changed();
    return n > 0;
}

// the handlers of an event in the order they run
static int handlers_for(const char *name, int *out, int max) {
    int n = 0;
    for (int i = 0; i < nhandlers && n < max; i++)
        if (!handlers[i].removed && !strcasecmp(handlers[i].name, name)) out[n++] = i;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0; j--) {
            const Handler *x = &handlers[out[j - 1]], *y = &handlers[out[j]];
            if (x->priority > y->priority || (x->priority == y->priority && x->seq < y->seq)) break;
            int t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    return n;
}
static uint32_t permanent_base(uint32_t ref);
// A form against a form filter, as NVSE matches them: the same form; a form of the filter's list; a reference whose
// base form is the filter (not for an argument that is a base form by declaration, which the port doesn't know: taken
// as a reference when it is one). A list as the form matches when every form of it does.
static int form_matches(uint32_t form_id, uint32_t filter_id, int level) {
    if (form_id == filter_id) return 1;
    uint32_t form = form_id ? fx->lookup_form(form_id) : 0, filter = filter_id ? fx->lookup_form(filter_id) : 0;
    if (!form || !filter || level > 100) return 0;
    if (FORM_TYPE(form) == FT_FORM_LIST) {
        for (uint32_t node = LIST_FIRST_NODE(form); node; node = rds32(node + 4))
            if (rds32(node) && !form_matches(FORM_ID(rds32(node)), filter_id, level + 1)) return 0;
        return 1;
    }
    if (FORM_TYPE(filter) == FT_FORM_LIST) {
        for (uint32_t node = LIST_FIRST_NODE(filter); node; node = rds32(node + 4))
            if (rds32(node) && form_matches(form_id, FORM_ID(rds32(node)), level + 1)) return 1;
        return 0;
    }
    if (FORM_TYPE(form) >= FT_REFR && FORM_TYPE(form) <= FT_LAST_REF) {
        uint32_t base = permanent_base(form);
        return base && FORM_ID(base) == filter_id;
    }
    return 0;
}
static int arrays_equal(uint32_t x, uint32_t y) {
    Arr *p = fme_arr(x), *q = fme_arr(y);
    if (!p || !q || p->kind != q->kind || p->n != q->n) return 0;
    for (uint32_t i = 0; i < p->n; i++)
        if (!vals_same(&p->el[i].key, &q->el[i].key) || !vals_same(&p->el[i].v, &q->el[i].v)) return 0;
    return 1;
}
static int value_matches(const Val *filter, const Val *arg) {
    switch (filter->type) {
    case V_NUM: return (float)filter->n == (float)arg->n;
    case V_FORM: return form_matches(arg->form, filter->form, 0);
    case V_STR: return !strcasecmp(filter->s ? filter->s : "", arg->s ? arg->s : "");
    case V_ARR: return arg->arr && arrays_equal(arg->arr, filter->arr);
    }
    return 1;
}
// The numbered filters against the calling reference and the event's arguments. A filter of the argument's kind has
// to match it; an array filter of another kind is a set of values, one of which has to. A filter past the last
// argument, or of the wrong kind, fails (NVSE reports those).
static int filters_match(const Handler *h, uint32_t this_ref_id, const Val *args, int nargs) {
    for (int i = 0; i < NFILTERS; i++) {
        if (!((h->filtered >> i) & 1)) continue;
        if (i > nargs) return 0;
        Val this_arg = {.type = V_FORM, .form = this_ref_id};
        const Val *arg = i ? &args[i - 1] : &this_arg, *f = &h->filter[i];
        if (f->type == arg->type && value_matches(f, arg)) continue;
        if (f->type != V_ARR) return 0;
        Arr *set = fme_arr(f->arr);
        int found = 0;
        for (uint32_t k = 0; set && k < set->n && !found; k++)
            found = set->el[k].v.type == arg->type && value_matches(&set->el[k].v, arg);
        if (!found) return 0;
    }
    return 1;
}
static void run_handler(int i, const char *event, EV *args, int nargs, uint32_t this_obj) {
    if (event_depth < 32) event_stack[event_depth] = event;
    event_depth++;
    EV res = call_script(handlers[i].handler, args, nargs, this_obj, 0);
    ev_free(&res);
    event_depth--;
}

static int priority_ok(int p) {
    return p <= PRI_MAX && p >= PRI_MIN;
}
static int set_handler(const FMECall *c, double *r, int alt) {
    ARGS(19, 0);
    Handler h;
    if (handler_args(a, na, &h, PRI_DEFAULT, !alt, alt)) {
        h.alt = (uint8_t)alt;
        if (h.priority != PRI_ANY && priority_ok(h.priority)) *r = handler_add(&h, 0);
        filter_free(&h);
    }
    DONE;
}
static int c_seteventhandler(const FMECall *c, double *r) {
    return set_handler(c, r, 0);
}
static int c_seteventhandleralt(const FMECall *c, double *r) {
    return set_handler(c, r, 1);
}
static int c_removeeventhandler(const FMECall *c, double *r) {
    ARGS(19, 0);
    Handler h;
    if (handler_args(a, na, &h, PRI_ANY, 1, 1)) {
        if (priority_ok(h.priority)) *r = handler_remove(&h, 0);
        filter_free(&h);
    }
    DONE;
}
static EV ev_of_val(const Val *v) {
    return v->type == V_FORM  ? ev_form(v->form)
           : v->type == V_STR ? ev_str(v->s)
           : v->type == V_ARR ? ev_arr(v->arr)
                              : ev_num(v->n);
}
// An event's handlers called with these arguments, on this reference. "first" and "second" filter the first two
// arguments when those are forms.
static void script_runner_event(const char *event);
static void dispatch(const char *name, uint32_t this_obj, const Val *args, int nargs) {
    int order[256], n = handlers_for(name, order, 256);
    uint32_t this_id = this_obj ? FORM_ID(this_obj) : 0;
    handling++;
    for (int k = 0; k < n; k++) {
        const Handler *h = &handlers[order[k]];
        if (h->removed) continue;
        if (h->first && (nargs < 1 || args[0].type != V_FORM || !form_matches(args[0].form, h->first, 0))) continue;
        if (h->second && (nargs < 2 || args[1].type != V_FORM || !form_matches(args[1].form, h->second, 0))) continue;
        if (!filters_match(h, this_id, args, nargs)) continue;
        EV ev[15];
        for (int i = 0; i < nargs; i++)
            ev[i] = ev_of_val(&args[i]);
        run_handler(order[k], name, ev, nargs, this_obj);
    }
    handling--;
    handlers_changed();
}
static const char *mod_file_name(uint8_t mod) {
    uint32_t dh = rds32(0x011c3f2cu), file = dh && mod < 255 ? rds32(dh + 0x21c + 4u * mod) : 0;
    return file ? (const char *)gp(file + 0x20) : "NVSE";
}
// DispatchEvent "name" [string map] [sender]: an event of scripts' own, its handlers called with one string map: the
// given one (or a new one) with eventName and eventSender (the sending mod's file, unless a sender is named) added.
// 1 also when nothing listens; 0 for one of NVSE's own events or a map that isn't a string map.
// how many parameters a function script takes (-1: not a function script). Its compiled data (form +0x30) starts
// with the name line, then the Function block (type 0x0d) with the parameter count at offset 15.
static int function_param_count(uint32_t id) {
    uint32_t locals, s = script_of(id, &locals), d = s ? rds32(s + 0x30) : 0;
    if (!d || rds8(d) != 0x1d || rds8(d + 4) != 0x10 || rds16(d + 8) != 0x0d) return -1;
    return rds8(d + 15);
}
static int c_dispatchevent(const FMECall *c, double *r) {
    ARGS(3, 0);
    if (!na || a[0].t != T_STR) {
        DONE;
    }
    const char *name = event_key(a[0].s);
    if (!event_exists(name)) {
        *r = 1;   // no handler was ever set for it
        DONE;
    }
    if (!event_is_users(name)) {
        DONE;
    }
    uint32_t map = 0;
    if (na > 1) {
        Arr *given = arr_of(&a[1]);
        if (!given || given->kind != ARR_STRINGMAP) {
            DONE;
        }
        map = a[1].arr;
    } else {
        map = fme_arr_new(ARR_STRINGMAP, x.mod);
    }
    Val key = {.type = V_STR, .s = (char *)"eventName"}, val = {.type = V_STR, .s = a[0].s};
    fme_arr_set(map, &key, &val);
    key.s = (char *)"eventSender";
    val.s = na > 2 && a[2].t == T_STR ? a[2].s : (char *)mod_file_name(x.mod);
    fme_arr_set(map, &key, &val);
    // NVSE compares "first" with the map itself here, so a handler with a "first" or "second" filter never runs
    Val arg = {.type = V_ARR, .arr = map};
    int order[256], n = handlers_for(name, order, 256);
    handling++;
    for (int k = 0; k < n; k++) {
        const Handler *h = &handlers[order[k]];
        if (h->removed || h->first || h->second || !filters_match(h, 0, &arg, 1)) continue;
        // the map is the one argument: NVSE reports a function with another number of parameters and passes it by
        int np = function_param_count(h->handler);
        if (np >= 0 && np != 1) {
            static int w;
            if (w++ < 10)
                fx->log("DispatchEvent %s: handler %08X takes %d parameters, the event gives 1: not run", name,
                        h->handler, np);
            continue;
        }
        EV ev = ev_arr(map);
        run_handler(order[k], name, &ev, 1, 0);
    }
    handling--;
    handlers_changed();
    *r = 1;
    DONE;
}
// DispatchEventAlt "name" [up to 15 arguments]: the handlers get the arguments one by one, and the calling reference.
// 1 when the event has never had a handler; 0 for an event scripts may not send.
static int c_dispatcheventalt(const FMECall *c, double *r) {
    ARGS(16, 0);
    if (!na || a[0].t != T_STR) {
        DONE;
    }
    const char *name = event_key(a[0].s);
    if (!event_exists(name)) {
        *r = 1;
        DONE;
    }
    if (!event_is_users(name) && strcasecmp(name, "nvsetestevent")) {
        DONE;
    }
    Val args[15];
    for (int i = 1; i < na; i++)
        args[i - 1] = to_val(&a[i]);
    dispatch(name, c->this_obj, args, na - 1);
    *r = 1;
    DONE;
}
// an event a native plugin sends (kNVSE's, fme_knvse.c): its handlers called with the arguments and the reference
static int event_has_handlers(const char *name);
void fme_plugin_event(const char *name, uint32_t this_obj, const Val *args, int n) {
    char key[64];
    snprintf(key, sizeof key, "%s", name);
    for (char *d = key; *d; d++)
        *d = (char)tolower((unsigned char)*d);
    if (!event_has_handlers(key)) return;
    dispatch(key, this_obj, args, n);
}
// the same, where the handlers' results matter: each result that was set (a number: kind 1, a string: kind 2) goes to
// `take`, and the next handler runs only while it returns 1 (NVSE's DispatchEventAlt with a result callback)
int fme_plugin_event_result(const char *name, uint32_t this_obj, const Val *args, int nargs,
                            int (*take)(void *ctx, int kind, double num, const char *str), void *ctx) {
    char key[64];
    snprintf(key, sizeof key, "%s", name);
    for (char *d = key; *d; d++)
        *d = (char)tolower((unsigned char)*d);
    if (!event_has_handlers(key)) return 0;
    int order[256], n = handlers_for(key, order, 256), ran = 0;
    uint32_t this_id = this_obj ? FORM_ID(this_obj) : 0;
    handling++;
    for (int k = 0; k < n; k++) {
        const Handler *h = &handlers[order[k]];
        if (h->removed) continue;
        if (h->first && (nargs < 1 || args[0].type != V_FORM || !form_matches(args[0].form, h->first, 0))) continue;
        if (h->second && (nargs < 2 || args[1].type != V_FORM || !form_matches(args[1].form, h->second, 0))) continue;
        if (!filters_match(h, this_id, args, nargs)) continue;
        EV ev[15];
        for (int i = 0; i < nargs; i++)
            ev[i] = ev_of_val(&args[i]);
        if (event_depth < 32) event_stack[event_depth] = key;
        event_depth++;
        call_had_result = 0;
        EV res = call_script(h->handler, ev, nargs, this_obj, 0);
        event_depth--;
        ran++;
        int go = 1;
        if (call_had_result && res.t == T_NUM) go = take(ctx, 1, res.n, NULL);
        else if (call_had_result && res.t == T_STR) go = take(ctx, 2, 0, res.s);
        ev_free(&res);
        if (!go) break;
    }
    handling--;
    handlers_changed();
    return ran;
}
// what a script hears of the event it is handling (GetCurrentEventName, fme_nvse_strings.c)
const char *fme_current_event(void) {
    return event_depth > 0 && event_depth <= 32 ? event_stack[event_depth - 1] : "";
}

// ForEachAlt array valueVariable [keyVariable]: as ForEach, but the element's value and key go straight into
// variables. With one variable and a map as the source, that variable gets the keys. The line holds the offset past
// its loop and then its arguments.
static int c_foreachalt(const FMECall *c, double *r) {
    *r = 0;
    uint32_t d = rds32(c->opcode_offset_ptr);
    uint32_t end;
    memcpy(&end, gp(c->script_data + d), 4);
    while (nloops && loops[nloops - 1].locals == c->locals && loops[nloops - 1].cond >= d + 4) {
        fe_done(&loops[nloops - 1]);
        nloops--;
    }
    Ctx x = ctx_of(c);
    uint32_t off = d + 4;
    int n = x.d[off++];
    EV a[3] = {{0}, {0}, {0}};
    for (int i = 0; i < n; i++) {
        EV e = eval_at(&x, &off, i > 0);   // the variables as variables
        if (i < 3)
            a[i] = e;
        else
            ev_free(&e);
    }
    wrs32(c->opcode_offset_ptr, off);
    Loop l = {.script = c->script, .locals = c->locals, .cond = d + 4, .start = off, .end = end, .fe = 3};
    Arr *src = n >= 2 && !x.err ? arr_of(&a[0]) : NULL;
    if (src && nloops < 64) {
        int value_ok = a[1].t == T_VAR && a[1].var, key_ok = n >= 3 && a[2].t == T_VAR && a[2].var;
        int map = src->kind != ARR_ARRAY, keys_are_text = src->kind == ARR_STRINGMAP;
        if (n < 3 && map && value_ok) {   // the one variable takes the keys
            l.keyvar = a[1].var;
            l.keytype = a[1].vt;
        } else {
            if (value_ok) {
                l.itvar = a[1].var;
                l.valtype = a[1].vt;
            }
            if (key_ok) {
                l.keyvar = a[2].var;
                l.keytype = a[2].vt;
            }
        }
        // a key variable has to be of the keys' kind; no variable at all is no loop
        int bad = (l.keyvar && (keys_are_text ? l.keytype != 2 : l.keytype > 1)) || (!l.itvar && !l.keyvar);
        if (bad)
            fail(&x, "ForEachAlt: the key variable isn't of the kind of the array's keys");
        else
            l.src = copy_array(a[0].t == T_ARR ? a[0].arr : (uint32_t)to_num(&a[0]), x.mod, 0);
    } else if (!x.err) {
        fail(&x, "ForEachAlt: the source isn't an array");
    }
    for (int i = 0; i < 3; i++)
        ev_free(&a[i]);
    if (!l.src) {
        pending_jump = (int32_t)end;
        return 1;
    }
    if_note(c, &l);
    if (!fe_step(c, &l)) {
        fe_done(&l);
        pending_jump = (int32_t)end;
        return 1;
    }
    loops[nloops++] = l;
    return 1;
}
// Jmp offset, Jmp_If_True condition offset, Jmp_If_False condition offset: what NVSE's newer script compiler writes for
// its own flow of control. The script goes on at that offset of its data; 1 when it jumped.
static int jump_line(const FMECall *c, double *r, int when) {   // when: -1 always, 0 if false, 1 if true
    ARGS(2, 0);
    int target = when < 0 ? 0 : 1;
    if (na > target && (when < 0 || truth(&a[0]) == when)) {
        pending_jump = (int32_t)to_num(&a[target]);
        *r = 1;
    }
    DONE;
}
static int c_jmp(const FMECall *c, double *r) {
    return jump_line(c, r, -1);
}
static int c_jmp_if_true(const FMECall *c, double *r) {
    return jump_line(c, r, 1);
}
static int c_jmp_if_false(const FMECall *c, double *r) {
    return jump_line(c, r, 0);
}
// @PushExecutionContext / @PopExecutionContext: NVSE's compiler puts these around a command whose arguments it
// compiled itself, so that the command's own argument reader finds the calling reference, the container and the
// command. Kept as NVSE keeps them, a stack per thread; popping an empty stack fails. Nothing in FME reads the stack:
// its argument reader gets all of that from the call itself.
static _Thread_local struct {
    uint32_t this_obj, container;
    uint16_t opcode;
} exec_contexts[64];
static _Thread_local int nexec_contexts;
static int c_push_context(const FMECall *c, double *r) {
    *r = 0;
    if (nexec_contexts < 64) {
        uint16_t op = 0;
        uint32_t off = rds32(c->opcode_offset_ptr);
        if (off >= 4) memcpy(&op, gp(c->script_data + off - 4), 2);
        exec_contexts[nexec_contexts].this_obj = c->this_obj;
        exec_contexts[nexec_contexts].container = c->containing_obj;
        exec_contexts[nexec_contexts].opcode = op;
    }
    nexec_contexts++;
    return 1;
}
static int c_pop_context(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    if (!nexec_contexts) return 0;
    nexec_contexts--;
    return 1;
}
// OnSell: the game marks it, but NVSE takes it where the barter menu moves the item (hooks.txt), to hand the handlers
// the item sold (a base form, where the game's own events give a reference) and who sold it. While they run,
// GetSoldItemInvRef (fme_nvse_refs.c) gives an inventory reference for the item.
uint32_t fme_sold_item, fme_sold_seller;   // the stack's object and the seller, while OnSell's handlers run
void fme_on_sell(CPU *c, uint32_t entry, uint32_t seller) {
    if (!(game_events_in_use & 0x4000) || entry < 0x10000 || seller < 0x10000) return;
    uint32_t item = rds32(entry + 8);
    if (!item || FORM_TYPE(seller) < FT_REFR || FORM_TYPE(seller) > FT_LAST_REF) return;
    if (!fx) fx = fme_api();
    CPU saved = *c;
    fme_sold_item = item;
    fme_sold_seller = seller;
    Val args[2] = {{.type = V_FORM, .form = FORM_ID(item)}, {.type = V_FORM, .form = FORM_ID(seller)}};
    dispatch("onsell", 0, args, 2);
    fme_sold_item = fme_sold_seller = 0;
    *c = saved;
}

// An item dropped into the world: NVSE takes it where the game has just made the reference for it (hooks.txt), since
// the game's own mark comes without the dropper's list. OnDrop: who dropped it, the new reference. OnDropItem: who
// dropped it, the item's base form.
void fme_on_drop(CPU *c, uint32_t dropper, uint32_t item, uint32_t dropped) {
    if (dropper < 0x10000) return;
    if (!fx) fx = fme_api();
    CPU saved = *c;
    Val args[2] = {{.type = V_FORM, .form = FORM_ID(dropper)}, {.type = V_FORM, .form = 0}};
    if (dropped >= 0x10000) {
        args[1].form = FORM_ID(dropped);
        dispatch("ondrop", 0, args, 2);
    }
    if (item >= 0x10000) {
        args[1].form = FORM_ID(item);
        dispatch("ondropitem", 0, args, 2);
    }
    *c = saved;
}

// ---- the events NVSE raises from hooks of its own (hooks.txt gives each its place in the game) ----
// A handler gets the one form the event is about; OnRepair gets an inventory reference for the item, who repaired it
// and 0 (the player's own repair) or 1 (a merchant's). Raised off the game's main thread, an event waits for the
// next frame. The reference and cell events (the last five) are passed by while a save is loading and for forms
// that are deleted or temporary (form flags 0x204020), as NVSE does.
enum {
    EV_APPLY_IMOD,
    EV_REMOVE_IMOD,
    EV_LOCK_BROKEN,
    EV_LOCKPICK_SUCCESS,
    EV_LOCKPICK_BROKEN,
    EV_TERMINAL_HACKED,
    EV_TERMINAL_HACK_FAILED,
    EV_REPAIR,
    EV_REPAIR_MERCHANT,
    EV_DISABLE,
    EV_ENABLE,
    EV_REF_SET_3D,
    EV_REF_UNSET_3D,
    EV_REF_ATTACH,
    EV_CELL_STATE,
    EV_CELL_REFS_LOADED,
};
static pthread_mutex_t game_event_lock;
static int event_has_handlers(const char *name) {
    for (int i = 0; i < nhandlers; i++)
        if (!handlers[i].removed && !strcasecmp(handlers[i].name, name)) return 1;
    return 0;
}
typedef struct {
    const char *name;
    Val args[3];
    int nargs;
} HookEvent;
static HookEvent hook_event_queue[512];
static int nhook_event_queue;
static void hook_event_send(CPU *c, const char *name, const Val *args, int nargs) {
    extern pthread_t fme_game_thread;
    extern int fme_game_thread_set;
    if (!event_has_handlers(name)) return;   // nobody listens
    if (!fme_game_thread_set || !pthread_equal(pthread_self(), fme_game_thread)) {
        pthread_mutex_lock(&game_event_lock);
        if (nhook_event_queue < 512) {
            HookEvent *e = &hook_event_queue[nhook_event_queue++];
            e->name = name;
            e->nargs = nargs;
            memcpy(e->args, args, sizeof args[0] * (size_t)nargs);
        }
        pthread_mutex_unlock(&game_event_lock);
        return;
    }
    if (!fx) fx = fme_api();
    CPU saved = *c;
    dispatch(name, 0, args, nargs);
    *c = saved;
}
static void hook_event_send_now(CPU *c, const char *name, const Val *args, int nargs) {
    extern pthread_t fme_game_thread;
    extern int fme_game_thread_set;
    if (!event_has_handlers(name) || !fme_game_thread_set || !pthread_equal(pthread_self(), fme_game_thread)) return;
    if (!fx) fx = fme_api();
    CPU saved = *c;
    dispatch(name, 0, args, nargs);
    *c = saved;
}
static int form_can_have_events(uint32_t form) {
    uint32_t saves = rds32(0x011ddf38u);   // BGSSaveLoadGame: flags at +0x244, 2 while a save loads
    if (saves && (rds32(saves + 0x244) & 2)) return 0;
    return !(rds32(form + 8) & 0x204020);
}
static void one_form_event(CPU *c, const char *name, uint32_t form) {
    if (form < 0x10000) return;
    Val arg = {.type = V_FORM, .form = FORM_ID(form)};
    hook_event_send(c, name, &arg, 1);
}
static uint32_t cells_refs_loaded[1024];   // cells OnCellRefsLoaded has run for (NVSE: once for a cell's form)
static int ncells_refs_loaded;
void fme_nvse_hook_event(CPU *c, int which, uint32_t a, uint32_t b) {
    int fme_inv_refs_for_item(uint32_t owner, uint32_t item, uint32_t *out, int max);
    switch (which) {
    case EV_APPLY_IMOD: one_form_event(c, "onapplyimod", a); break;
    case EV_REMOVE_IMOD: one_form_event(c, "onremoveimod", a); break;
    case EV_LOCK_BROKEN: one_form_event(c, "onlockbroken", a); break;
    case EV_LOCKPICK_SUCCESS: one_form_event(c, "onlockpicksuccess", a); break;
    case EV_LOCKPICK_BROKEN: one_form_event(c, "onlockpickbroken", a); break;
    case EV_TERMINAL_HACKED: one_form_event(c, "onterminalhacked", a); break;
    case EV_TERMINAL_HACK_FAILED: one_form_event(c, "onterminalhackfailed", a); break;
    case EV_REPAIR:
    case EV_REPAIR_MERCHANT: {   // a: the repaired item's inventory entry (its base form at +8); b: who repaired it
        uint32_t player = rds32(0x011dea3cu), item = a >= 0x10000 ? rds32(a + 8) : 0, inv = 0;
        if (!player || !item || !event_has_handlers("onrepair")) break;
        if (which == EV_REPAIR) b = player;
        fme_inv_refs_for_item(player, item, &inv, 1);
        Val args[3] = {{.type = V_FORM, .form = inv},
                       {.type = V_FORM, .form = b >= 0x10000 ? FORM_ID(b) : 0},
                       {.type = V_NUM, .n = which == EV_REPAIR_MERCHANT}};
        hook_event_send(c, "onrepair", args, 3);
        break;
    }
    case EV_DISABLE: one_form_event(c, "ondisable", a); break;
    case EV_ENABLE: one_form_event(c, "onenable", a); break;
    case EV_REF_SET_3D:
        if (a >= 0x10000 && form_can_have_events(a)) one_form_event(c, "onrefset3d", a);
        break;
    case EV_REF_UNSET_3D:   // only a reference that has 3D to lose (its render state at +0x64)
        if (a >= 0x10000 && rds32(a + 0x64) && form_can_have_events(a)) one_form_event(c, "onrefunset3d", a);
        break;
    case EV_REF_ATTACH:
        if (a >= 0x10000 && form_can_have_events(a)) one_form_event(c, "onrefattach", a);
        break;
    case EV_CELL_STATE:   // a cell's load state (+0x26) about to become b: 4 detaching, 6 attached
        if (a < 0x10000) break;
        wrs8(a + 0x26, (uint8_t)b);   // the handlers see the new state, as with NVSE; the game sets it again
        if (!form_can_have_events(a)) break;
        if (b == 4) one_form_event(c, "oncelldetach", a);
        if (b == 6) one_form_event(c, "oncellattach", a);
        break;
    case EV_CELL_REFS_LOADED: {   // attached, with its loaded data (+0xc4) and no reference still queued (+0xa0, +0xa4)
        if (a < 0x10000 || rds8(a + 0x26) != 6 || !rds32(a + 0xc4) || rds32(a + 0xa0) || rds32(a + 0xa4)) break;
        int seen = 0;
        pthread_mutex_lock(&game_event_lock);
        for (int i = 0; i < ncells_refs_loaded && i < 1024; i++)
            if (cells_refs_loaded[i] == a) seen = 1;
        if (!seen) cells_refs_loaded[ncells_refs_loaded++ % 1024] = a;
        pthread_mutex_unlock(&game_event_lock);
        if (!seen && form_can_have_events(a)) one_form_event(c, "oncellrefsloaded", a);
        break;
    }
    }
}
// RuntimeScriptError: a script error of the kind NVSE reports, its text as the argument (the texts here are FME's own)
static void script_error_event(const char *what) {
    static _Thread_local int inside;
    if (inside || !event_has_handlers("runtimescripterror")) return;
    extern pthread_t fme_game_thread;
    extern int fme_game_thread_set;
    if (!fme_game_thread_set || !pthread_equal(pthread_self(), fme_game_thread)) return;
    inside = 1;
    Val arg = {.type = V_STR, .s = (char *)what};
    dispatch("runtimescripterror", 0, &arg, 1);
    inside = 0;
}
// The game starting anew or being left: NewGame, ExitToMainMenu, QQQ (the console's quit), ExitGame. No arguments.
// A save file deleted or renamed: NVSE passes the path of its own co-save (the save's path with .nvse for .fos) as
// DeleteGame / RenameGame / RenameNewGame, and the save's file name as DeleteGameName; RenameGameName and
// RenameNewGameName get the same paths as the two before them (so it is in NVSE).
static void cosave_path(char *out, size_t n, const char *save) {
    snprintf(out, n, "%s", save);
    char *fos = strcasestr(out, ".fos");
    if (fos && strlen(fos) + 1 < 64) {
        char rest[64];
        snprintf(rest, sizeof rest, "%s", fos + 4);   // ".bak" endings stay
        snprintf(fos, n - (size_t)(fos - out), ".nvse%s", rest);
    }
}
void fme_nvse_game_event(CPU *c, int which, uint32_t a, uint32_t b) {
    static const char *const plain[] = {"newgame", "exittomainmenu", "qqq", "exitgame"};
    if (which == 0) {
        void fme_nosave_reset(void);
        fme_nosave_reset();   // ToggleDisableSaves starts over (fme_jip.c)
        fme_delayed_clear();
    }
    if (which < 4) {
        hook_event_send(c, plain[which], NULL, 0);
        return;
    }
    char one[600], two[600];
    Val arg = {.type = V_STR, .s = one};
    if (a < 0x10000) return;
    cosave_path(one, sizeof one, (const char *)gp(a));
    if (which == 4) {   // deleted
        hook_event_send_now(c, "deletegame", &arg, 1);
        const char *path = (const char *)gp(a), *slash = strrchr(path, '\\'), *fwd = strrchr(path, '/');
        if (fwd > slash) slash = fwd;
        snprintf(two, sizeof two, "%s", slash ? slash + 1 : path);
        arg.s = two;
        hook_event_send_now(c, "deletegamename", &arg, 1);
    } else if (b >= 0x10000) {   // renamed: a the old path, b the new one
        hook_event_send_now(c, "renamegame", &arg, 1);
        hook_event_send_now(c, "renamegamename", &arg, 1);
        cosave_path(two, sizeof two, (const char *)gp(b));
        arg.s = two;
        hook_event_send_now(c, "renamenewgame", &arg, 1);
        hook_event_send_now(c, "renamenewgamename", &arg, 1);
    }
}
_Thread_local uint32_t fme_hook_this;   // the object of a call a hook wants to act after (hooks.txt)

// CompileScript "file" [compile again]: a script file under Data/nvse/user_defined_functions compiled to a function
// script, to call. Compiled once and kept, unless asked to compile again. NVSE compiles every file there when the
// game starts; here a file is compiled when first asked for. Nothing (0) for a file that isn't there, has no
// extension or doesn't compile.
static int c_compilescript(const FMECall *c, double *r) {
    ARGS(2, 0);
    if (!na || a[0].t != T_STR || !a[0].s[0]) {
        DONE;
    }
    char path[256];
    snprintf(path, sizeof path, "%s", a[0].s);
    for (char *p = path; *p; p++)
        if (*p == '\\') *p = '/';
    int again = na > 1 && truth(&a[1]), at = -1;
    for (int i = 0; i < nfile_scripts; i++)
        if (!strcasecmp(file_scripts[i].path, path)) at = i;
    uint32_t script = at >= 0 && !again ? file_scripts[at].script : 0;
    const char *slash = strrchr(path, '/'), *dot = strrchr(path, '.');
    if (!script && dot && (!slash || dot > slash)) {
        char full[1400];
        snprintf(full, sizeof full, "%s/Data/nvse/user_defined_functions/%s", rt_game_dir, path);
        FILE *f = fopen(full, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            // room in front for a name line: NVSE names the script itself, so a file may start without one
            char head[400], *src = n >= 0 ? malloc((size_t)n + sizeof head + 1) : NULL;
            if (src) {
                static int count;
                const char *stem = slash ? slash + 1 : path;
                int h = snprintf(head, sizeof head, "scn nvseRuntimeScript%d%.*s\n", count++, (int)(dot - stem), stem);
                for (char *p = head + 4; *p && *p != '\n'; p++)
                    if (!isalnum((unsigned char)*p)) *p = '_';
                char *text = src + h;
                text[fread(text, 1, (size_t)n, f)] = 0;
                const char *first = text;
                if (!strncmp(first, "\xef\xbb\xbf", 3)) first += 3;
                first += strspn(first, " \t\r\n");
                int named = !strncasecmp(first, "scn", 3) || !strncasecmp(first, "scriptname", 10);
                if (named)
                    memmove(src, text, strlen(text) + 1);
                else
                    memcpy(src, head, (size_t)h);
                uint32_t fme_script_from_source(const char *);
                script = fme_script_from_source(src);
                free(src);
            }
            fclose(f);
        }
        if (script && (at >= 0 || nfile_scripts < 256)) {
            if (at < 0) at = nfile_scripts++;
            snprintf(file_scripts[at].path, sizeof file_scripts[at].path, "%s", path);
            file_scripts[at].script = script;
        }
    }
    if (script) {
        uint32_t id = FORM_ID(script);
        memcpy(r, &id, 4);
    }
    DONE;
}

// ---- asking about handlers ----
// A handler as scripts see it: [script, filters], the filters a string map of "first", "second" and the numbered ones
// by their number as text.
static uint32_t handler_as_array(const Handler *h, uint8_t mod) {
    uint32_t arr = fme_arr_new(ARR_ARRAY, mod), filters = fme_arr_new(ARR_STRINGMAP, mod);
    Val v = {.type = V_FORM, .form = h->handler};
    fme_arr_push(arr, &v);
    if (h->first) {
        Val k = {.type = V_STR, .s = (char *)"first"}, f = {.type = V_FORM, .form = h->first};
        fme_arr_set(filters, &k, &f);
    }
    if (h->second) {
        Val k = {.type = V_STR, .s = (char *)"second"}, f = {.type = V_FORM, .form = h->second};
        fme_arr_set(filters, &k, &f);
    }
    for (int i = 0; i < NFILTERS; i++)
        if ((h->filtered >> i) & 1) {
            char n[8];
            snprintf(n, sizeof n, "%d", i);
            Val k = {.type = V_STR, .s = n};
            fme_arr_set(filters, &k, &h->filter[i]);
        }
    v = (Val){.type = V_ARR, .arr = filters};
    fme_arr_push(arr, &v);
    return arr;
}
static void value_text(const Val *v, char *out, size_t cap) {
    if (v->type == V_FORM)
        snprintf(out, cap, "%08X", v->form);
    else if (v->type == V_STR)
        snprintf(out, cap, "\"%s\"", v->s ? v->s : "");
    else if (v->type == V_ARR)
        snprintf(out, cap, "array %u", v->arr);
    else
        snprintf(out, cap, "%g", v->n);
}
static void filters_text(const Handler *h, char *out, size_t cap) {
    size_t o = 0;
    out[0] = 0;
    if (h->first) o += (size_t)snprintf(out + o, cap - o, "\"first\"::%08X", h->first);
    if (h->second && o < cap) o += (size_t)snprintf(out + o, cap - o, "%s\"second\"::%08X", o ? ", " : "", h->second);
    for (int i = 0; i < NFILTERS && o < cap; i++)
        if ((h->filtered >> i) & 1) {
            char v[160];
            value_text(&h->filter[i], v, sizeof v);
            o += (size_t)snprintf(out + o, cap - o, "%s%d::%s", o ? ", " : "", i, v);
        }
    if (!o) snprintf(out, cap, "(None)");
}
// What DumpEventHandlers and GetEventHandlers take: [event] [script] [priority] [arguments an event might come with].
// With arguments, only the handlers whose numbered filters would let that event through are given.
typedef struct {
    const char *event;   // NULL: every event
    uint32_t script;
    int priority;
    Val args[15];
    int nargs;
    uint32_t this_id;
    int ok;
} HandlerQuery;
static HandlerQuery handler_query(const FMECall *c, const EV *a, int na) {
    HandlerQuery q = {.priority = PRI_ANY, .ok = 1, .this_id = c->this_obj ? FORM_ID(c->this_obj) : 0};
    if (na > 0 && a[0].t == T_STR && a[0].s[0]) {
        q.event = event_key(a[0].s);
        if (!event_exists(q.event)) q.ok = 0;   // an event nobody knows
    }
    if (na > 1 && a[1].t == T_FORM) q.script = a[1].form;
    if (na > 2) q.priority = (int)to_num(&a[2]);
    for (int i = 3; i < na && q.nargs < 15; i++)
        q.args[q.nargs++] = to_val(&a[i]);
    if (!q.event && q.nargs) q.ok = 0;   // arguments need an event to go with
    return q;
}
static int query_takes(const HandlerQuery *q, const Handler *h) {
    return !h->removed && (!q->script || q->script == h->handler) &&
           (!q->nargs || filters_match(h, q->this_id, q->args, q->nargs));
}
static int c_dumpeventhandlers(const FMECall *c, double *r) {
    ARGS(18, 0);
    HandlerQuery q = handler_query(c, a, na);
    if (!q.ok) {
        DONE;
    }
    fx->console_print("DumpEventHandlers >> Beginning dump.");
    for (int pass = 0; pass < (int)(NGAME_EVENTS + NOTHER_EVENTS) + nuser_events; pass++) {
        const char *name = pass < (int)NGAME_EVENTS ? game_events[pass].name
                           : pass < (int)(NGAME_EVENTS + NOTHER_EVENTS)
                               ? other_events[pass - (int)NGAME_EVENTS]
                               : user_events[pass - (int)(NGAME_EVENTS + NOTHER_EVENTS)];
        if (q.event && strcasecmp(q.event, name)) continue;
        fx->console_print("== Dumping for event %s ==", name);
        int order[256], n = handlers_for(name, order, 256);
        for (int k = 0; k < n; k++) {
            const Handler *h = &handlers[order[k]];
            if ((q.priority != PRI_ANY && h->priority != q.priority) || !query_takes(&q, h)) continue;
            char f[512];
            filters_text(h, f, sizeof f);
            fx->console_print(">> Priority: %i, handler: %08X, filters: %s", h->priority, h->handler, f);
        }
    }
    DONE;
}
// One event's handlers: with a priority, an array of them (a handler the query leaves out leaves a gap); without, a
// map from each priority that has any to such an array.
static uint32_t event_handlers_array(const HandlerQuery *q, const char *name, uint8_t mod) {
    int order[256], n = handlers_for(name, order, 256);
    uint32_t result = fme_arr_new(q->priority != PRI_ANY ? ARR_ARRAY : ARR_MAP, mod);
    for (int k = 0; k < n;) {
        int priority = handlers[order[k]].priority, at = 0;
        uint32_t group = q->priority != PRI_ANY ? result : fme_arr_new(ARR_ARRAY, mod);
        for (; k < n && handlers[order[k]].priority == priority; k++, at++) {
            const Handler *h = &handlers[order[k]];
            if ((q->priority != PRI_ANY && priority != q->priority) || !query_takes(q, h)) continue;
            Val key = {.type = V_NUM, .n = at}, v = {.type = V_ARR, .arr = handler_as_array(h, mod)};
            fme_arr_set(group, &key, &v);
        }
        if (q->priority == PRI_ANY && fme_arr(group)->n) {
            Val key = {.type = V_NUM, .n = priority}, v = {.type = V_ARR, .arr = group};
            fme_arr_set(result, &key, &v);
        }
    }
    return result;
}
static int c_geteventhandlers(const FMECall *c, double *r) {
    ARGS(18, 0);
    HandlerQuery q = handler_query(c, a, na);
    if (!q.ok) {
        DONE;
    }
    if (q.event) {
        *r = event_handlers_array(&q, q.event, x.mod);
        DONE;
    }
    uint32_t all = fme_arr_new(ARR_STRINGMAP, x.mod);   // every event there is, by name
    *r = all;
    for (int pass = 0; pass < (int)(NGAME_EVENTS + NOTHER_EVENTS) + nuser_events; pass++) {
        const char *name = pass < (int)NGAME_EVENTS ? game_events[pass].name
                           : pass < (int)(NGAME_EVENTS + NOTHER_EVENTS)
                               ? other_events[pass - (int)NGAME_EVENTS]
                               : user_events[pass - (int)(NGAME_EVENTS + NOTHER_EVENTS)];
        Val key = {.type = V_STR, .s = (char *)name}, v = {.type = V_ARR, .arr = event_handlers_array(&q, name, x.mod)};
        fme_arr_set(all, &key, &v);
    }
    DONE;
}
// IsEventHandlerFirst / IsEventHandlerLast / GetHigherPriorityEventHandlers / GetLowerPriorityEventHandlers
// "event" script priority [scripts to leave out]: looking from the script's handler at that priority towards the
// start (first, higher) or the end (last, lower) of the order the event's handlers run in. Other scripts' handlers
// found on the way: none allowed (first / last), or collected in a map by priority (higher / lower: one handler per
// priority, the last one seen). Nothing (0) unless the script has a handler at exactly that priority.
static int walk_handlers(const FMECall *c, double *r, int towards_start, int collect) {
    ARGS(6, 0);
    if (na < 3 || a[0].t != T_STR || a[1].t != T_FORM) {
        DONE;
    }
    int start = (int)to_num(&a[2]);
    if (start == PRI_ANY) {
        DONE;   // "Cannot use reserved priority 0 for this function."
    }
    uint32_t ignore = na > 3 && a[3].t == T_FORM ? a[3].form : 0;
    const char *name = event_key(a[0].s);
    int order[256], n = handlers_for(name, order, 256), found = 0, clear = 1, any_at_start = 0;
    uint32_t result = collect ? fme_arr_new(ARR_MAP, x.mod) : 0;
    for (int k = 0; k < n; k++)
        if (handlers[order[k]].priority == start) any_at_start = 1;
    // towards the start: from the last handler of the start priority back to the first of all; towards the end: from
    // the first handler of the start priority on (or, when no handler has that priority, nothing)
    for (int step = 0; step < n && any_at_start; step++) {
        int k = towards_start ? n - 1 - step : step;
        const Handler *h = &handlers[order[k]];
        if (towards_start ? h->priority < start : h->priority > start) continue;
        if (ignore && form_matches(h->handler, ignore, 0)) continue;
        if (h->handler != a[1].form) {
            clear = 0;
            if (collect) {
                Val key = {.type = V_NUM, .n = h->priority}, v = {.type = V_ARR, .arr = handler_as_array(h, x.mod)};
                fme_arr_set(result, &key, &v);
            } else {
                break;
            }
        } else if (h->priority == start) {
            found = 1;
        }
    }
    if (collect)
        *r = found ? result : 0;
    else
        *r = found && clear;
    DONE;
}
static int c_iseventhandlerfirst(const FMECall *c, double *r) {
    return walk_handlers(c, r, 1, 0);
}
static int c_iseventhandlerlast(const FMECall *c, double *r) {
    return walk_handlers(c, r, 0, 0);
}
static int c_higherhandlers(const FMECall *c, double *r) {
    return walk_handlers(c, r, 1, 1);
}
static int c_lowerhandlers(const FMECall *c, double *r) {
    return walk_handlers(c, r, 0, 1);
}
// a save loads (fme_nvse_game.c): the handlers SetEventHandlerAlt set are gone, SetEventHandler's stay
void fme_events_on_load(void) {
    for (int i = 0; i < nhandlers; i++)
        if (handlers[i].alt) handlers[i].removed = 1;
    handlers_changed();
    fme_delayed_clear();
}

// ---- the game's events ----
// The game marks an event on the scripts of a reference in one function, ScriptEventList's MarkEvent (0x5ac750:
// the other form of the event, the reference's extra data list, the event's mask): hooks.txt calls fme_mark_event
// there. As in NVSE: the list has to belong to a reference (the vtable says so); a mark equal to the one before it
// (same reference, form and event) is the game marking twice and is dropped, and a hit is dropped while it repeats the
// last hit's pair (the game marks hits several times for enchanted weapons and spells).
#define REF_OF_EXTRA_LIST(list) ((list) - 0x44)   // TESObjectREFR::extraDataList
#define REF_BASE_FORM(ref) rds32((ref) + 0x20)
enum { XD_LEVELED_CREATURE = 0x2e };    // ExtraLeveledCreature: the real base form at +0xc
#define FNV_EXTRA_BY_TYPE 0x00410220u   // BaseExtraList::GetExtraData(type) (thiscall)
static int is_reference_object(uint32_t p) {
    static const uint32_t vtables[] = {
        0x0108aa3c, 0x01086a6c, 0x010870ac, 0x0102f55c, 0x0108a49c, 0x01084254, 0x0108ee04,
        0x010900dc, 0x0108c3c4, 0x0108ea64, 0x0108f2f4, 0x0108f674, 0x0108fa44, 0x01085954,
        0x0107b394, 0x0107a554, 0x0107a8f4, 0x0107ad84, 0x0107b8c4,
    };   // the player, characters, creatures, plain references, projectiles and explosions of every kind
    if (p < 0x10000) return 0;
    uint32_t vt = rds32(p);
    for (size_t i = 0; i < sizeof vtables / sizeof vtables[0]; i++)
        if (vt == vtables[i]) return 1;
    return 0;
}
// a reference's base form; for a creature or character made from a leveled list, the one the list gave
static uint32_t permanent_base(uint32_t ref) {
    uint32_t base = REF_BASE_FORM(ref);
    if (base && (FORM_ID(base) >> 24) == 0xff) {
        uint32_t type = XD_LEVELED_CREATURE, x = fx->call_this(FNV_EXTRA_BY_TYPE, ref + 0x44, 1, &type);
        if (x && rds32(x + 0xc)) return rds32(x + 0xc);
    }
    return base;
}
typedef struct {
    int event;
    uint32_t ref, other;   // form ids
} GameEvent;
static GameEvent game_event_queue[256];
static int ngame_event_queue;
static pthread_mutex_t game_event_lock = PTHREAD_MUTEX_INITIALIZER;
static void game_event_run(const GameEvent *e) {
    uint32_t ref = fx->lookup_form(e->ref);
    if (!ref) return;
    const char *name = game_events[e->event].name;
    int order[256], n = handlers_for(name, order, 256);
    handling++;
    for (int k = 0; k < n; k++) {
        const Handler *h = &handlers[order[k]];
        if (h->removed) continue;
        if (h->first && h->first != e->ref) {
            uint32_t base = permanent_base(ref);
            if (!base || FORM_ID(base) != h->first) continue;
        }
        if (h->second && h->second != e->other) continue;
        Val vals[2] = {{.type = V_FORM, .form = e->ref}, {.type = V_FORM, .form = e->other}};
        if (!filters_match(h, 0, vals, 2)) continue;
        EV args[2] = {ev_form(e->ref), ev_form(e->other)};
        run_handler(order[k], name, args, 2, 0);
    }
    handling--;
    handlers_changed();
}
static void fx_log_event(uint32_t mask, uint32_t list, uint32_t other) {
    if (!fx) fx = fme_api();
    static int n;
    if (n++ < 400)
        fx->log("event mark: mask %08x list %08x other %08x (in use %08x)", mask, list, other, game_events_in_use);
}
static void game_event_from(CPU *c, uint32_t ref, uint32_t other, uint32_t mask);
void fme_mark_event(CPU *c) {
    uint32_t other = rds32(c->esp + 4), list = rds32(c->esp + 8), mask = rds32(c->esp + 12);
    static int trace = -1;
    if (trace < 0) trace = getenv("FME_EVENT_TRACE") != NULL;
    if (trace && (mask & 0x1f)) fx_log_event(mask, list, other);
    if (!list || !(game_events_in_use & mask)) return;
    if (mask == 0x4000) return;   // OnSell comes from the barter menu instead (fme_on_sell)
    game_event_from(c, REF_OF_EXTRA_LIST(list), other, mask);
}
// OnActivate: where a reference is activated (hooks.txt): the reference, and who activates it
void fme_on_activate(CPU *c, uint32_t ref, uint32_t activator) {
    if (!(game_events_in_use & 0x01000000) || ref < 0x10000) return;
    game_event_from(c, ref, activator, 0x01000000);
}
// The events NVSE raises for its plugin messages: a save being loaded ("preloadgame", then "loadgame", each with the
// save's file name), a save loaded ("postloadgame", 1), a save written ("savegame", its file name)
void fme_event_save_name(CPU *c, const char *event, const char *save) {
    if (!fx) fx = fme_api();
    CPU saved = *c;
    char text[280];   // the file's name, with its extension as NVSE gives it
    size_t l = strlen(save);
    snprintf(text, sizeof text, "%s%s", save, l > 4 && !strcasecmp(save + l - 4, ".fos") ? "" : ".fos");
    Val arg = {.type = V_STR, .s = text};
    dispatch(event, 0, &arg, 1);
    script_runner_event(event);
    *c = saved;
}
static int post_load_due;
void fme_event_loaded(void) {
    post_load_due = 1;
}
// OnActorEquip: the game doesn't always mark it, so NVSE also takes it where an actor puts an item on (hooks.txt):
// the actor, and the item's base form
void fme_on_actor_equip(CPU *c, uint32_t actor, uint32_t item) {
    if (getenv("FME_EVENT_TRACE")) fx_log_event(2, actor, item);
    if (!(game_events_in_use & 2) || actor < 0x10000) return;
    game_event_from(c, actor, item, 2);
}
static void game_event_from(CPU *c, uint32_t ref, uint32_t other, uint32_t mask) {
    if (!is_reference_object(ref)) return;
    static uint32_t last_ref, last_other, last_mask, hit_victim, hit_attacker, hitwith_actor, hitwith_weapon;
    if (ref == last_ref && other == last_other && mask == last_mask) return;
    last_ref = ref;
    last_other = other;
    last_mask = mask;
    int event = -1;
    for (size_t i = 0; i < NGAME_EVENTS; i++)
        if (game_events[i].mask == mask) event = (int)i;
    if (event < 0) return;
    if (mask == 0x100) {
        if (ref == hitwith_actor && other == hitwith_weapon) return;
        hitwith_actor = ref;
        hitwith_weapon = other;
    } else if (mask == 0x80) {
        if (ref == hit_victim && other == hit_attacker) return;
        hit_victim = ref;
        hit_attacker = other;
    }
    GameEvent e = {event, FORM_ID(ref), other >= 0x10000 ? FORM_ID(other) : 0};
    extern pthread_t fme_game_thread;
    extern int fme_game_thread_set;
    // handlers run at once, inside the game's work on the event, when this is the game's main thread; a mark from
    // another thread waits for the next frame
    if (!fme_game_thread_set || !pthread_equal(pthread_self(), fme_game_thread)) {
        pthread_mutex_lock(&game_event_lock);
        if (ngame_event_queue < 256) game_event_queue[ngame_event_queue++] = e;
        pthread_mutex_unlock(&game_event_lock);
        return;
    }
    if (!fx) fx = fme_api();
    CPU saved = *c;   // the game function goes on from where the hook found it
    game_event_run(&e);
    *c = saved;
}
void fme_game_events_frame(void) {
    if (post_load_due) {   // the first frame after a load
        post_load_due = 0;
        void fme_itr_post_load(void);
        fme_itr_post_load();
        void fme_compile_sources_after_load(void);
        fme_compile_sources_after_load();   // scripts shipped as source text, put back by the load (fme_script.c)
        if (!fx) fx = fme_api();
        Val arg = {.type = V_NUM, .n = 1};
        dispatch("postloadgame", 0, &arg, 1);
        script_runner_event("postloadgame");
    }
    if (nhook_event_queue) {
        static HookEvent hq[512];
        pthread_mutex_lock(&game_event_lock);
        int hn = nhook_event_queue;
        memcpy(hq, hook_event_queue, sizeof hq[0] * (size_t)hn);
        nhook_event_queue = 0;
        pthread_mutex_unlock(&game_event_lock);
        if (!fx) fx = fme_api();
        for (int i = 0; i < hn; i++) {
            dispatch(hq[i].name, 0, hq[i].args, hq[i].nargs);
            script_runner_event(hq[i].name);
        }
    }
    if (!ngame_event_queue) return;
    GameEvent q[256];
    pthread_mutex_lock(&game_event_lock);
    int n = ngame_event_queue;
    memcpy(q, game_event_queue, sizeof q[0] * (size_t)n);
    ngame_event_queue = 0;
    pthread_mutex_unlock(&game_event_lock);
    for (int i = 0; i < n; i++)
        game_event_run(&q[i]);
}
// ---- JIP LN's script runner ----
// Loose script files in Data/nvse/plugins/scripts, each run at the moment its first two letters name (JIP LN NVSE's
// behaviour, read in its source; nothing copied): gr_ once when the game starts, gl_ after every load, ng_ on a new
// game, ln_ after a load or a new game, sg_ after a save, xm_ on going back to the main menu, xg_ on quitting.
// Names are case-insensitive and the third character must be '_'. A file is compiled once, as a partial script (no
// scn or begin block, as for console lines), and run with no calling reference. On each of those moments xNVSE's own
// event handlers run first and plugins are told after (PluginManager::Dispatch_Message), so these run after the
// handlers for the same moment: a handler a gl_ file registers for "PostLoadGame" first fires on the next load.
typedef struct {
    char name[128];
    char on[3];
    uint32_t script;
} RunnerScript;
static RunnerScript runner_scripts[256];
static int nrunner_scripts;
uint32_t fme_script_from_source(const char *);
// a folder under the game folder, its parts matched without regard to case (mods ship "NVSE" and "nvse")
static DIR *open_dir_ci(const char *rel, char *found, size_t n) {
    snprintf(found, n, "%s", rt_game_dir);
    char parts[256];
    snprintf(parts, sizeof parts, "%s", rel);
    for (char *part = strtok(parts, "/"); part; part = strtok(NULL, "/")) {
        DIR *d = opendir(found);
        if (!d) return NULL;
        struct dirent *e;
        int hit = 0;
        while ((e = readdir(d)))
            if (!strcasecmp(e->d_name, part)) {
                size_t l = strlen(found);
                snprintf(found + l, n - l, "/%s", e->d_name);
                hit = 1;
                break;
            }
        closedir(d);
        if (!hit) return NULL;
    }
    return opendir(found);
}
// Each run gets variables of its own. Left to the game (Script::Execute with none), they would be a temporary set
// freed when the run ends, and a lambda the file made (an event handler, as SetEventHandler with a {...} => form)
// would later read freed memory. As for called functions (call_script_s): freed after the run unless a lambda took them.
static void runner_run(RunnerScript *r) {
    int depth0 = nlambdas;
    uint32_t locals = fx->call_this(FNV_SCRIPT_CLONE_LOCALS, r->script, 0, NULL);
    uint32_t q[4] = {0, locals, 0, 0};
    fx->call_this(0x005ac1e0u, r->script, 4, q);   // Script::Execute(no reference, these variables)
    int kept = 0;
    for (int i = depth0; i < nlambdas; i++)
        if (lambdas[i].locals == locals) kept = 1;
    if (locals && !kept) {
        fx->call_this(FNV_LOCALS_DTOR, locals, 0, NULL);
        fx->call(FNV_GAME_FREE, 1, &locals);
    }
}
void fme_script_runner_init(void) {
    static int done;
    if (done) return;
    done = 1;
    if (!fx) fx = fme_api();
    char dir[1200];
    DIR *d = open_dir_ci("Data/nvse/plugins/scripts", dir, sizeof dir);
    if (!d) return;
    static const char *const ons[] = {"gr", "gl", "ng", "ln", "sg", "xm", "xg", "gx"};
    struct dirent *e;
    char *names[256];
    int nn = 0;
    while ((e = readdir(d)) && nn < 256) {
        size_t l = strlen(e->d_name);
        if (l > 7 && e->d_name[2] == '_' && !strcasecmp(e->d_name + l - 4, ".txt")) names[nn++] = strdup(e->d_name);
    }
    closedir(d);
    for (int i = 0; i < nn; i++) {
        char *nm = names[i], on[3] = {(char)tolower((unsigned char)nm[0]), (char)tolower((unsigned char)nm[1]), 0};
        int known = 0;
        for (size_t k = 0; k < sizeof ons / sizeof *ons; k++) known |= !strcmp(on, ons[k]);
        if (!known) {
            fx->log("script runner: %s: not a moment it runs at, left alone", nm);
            free(nm);
            continue;
        }
        char path[1500];
        snprintf(path, sizeof path, "%s/%s", dir, nm);
        FILE *f = fopen(path, "rb");
        char *src = NULL;
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (n >= 0 && (src = malloc((size_t)n + 1))) src[fread(src, 1, (size_t)n, f)] = 0;
            fclose(f);
        }
        const char *text = src && !strncmp(src, "\xef\xbb\xbf", 3) ? src + 3 : src;
        // the compiler wants a name line; JIP gives the file name as the script's name instead
        char *named = NULL;
        if (text) {
            const char *first = text + strspn(text, " \t\r\n");
            if (strncasecmp(first, "scn", 3) && strncasecmp(first, "scriptname", 10)) {
                size_t l = strlen(text);
                named = malloc(l + 160);
                int h = snprintf(named, 160, "scn fmeRunner%d_", i);
                for (const char *q = nm; *q && q < nm + 100 && h < 150; q++)
                    named[h++] = isalnum((unsigned char)*q) ? *q : '_';
                named[h++] = '\n';
                memcpy(named + h, text, l + 1);
                text = named;
            }
        }
        uint32_t script = text ? fme_script_from_source(text) : 0;
        free(named);
        free(src);
        const char *fme_compile_error_text(void);
        fx->log("script runner: %s %s%s%s", nm, script ? "compiled" : "did not compile",
                script || !fme_compile_error_text()[0] ? "" : ": ", script ? "" : fme_compile_error_text());
        if (script && !strcmp(on, "gr")) {
            RunnerScript once = {.script = script};
            snprintf(once.name, sizeof once.name, "%s", nm);
            runner_run(&once);
        } else if (script && nrunner_scripts < 256) {
            RunnerScript *r = &runner_scripts[nrunner_scripts++];
            snprintf(r->name, sizeof r->name, "%s", nm);
            memcpy(r->on, on, 3);
            r->script = script;
        }
        free(nm);
    }
}
// after the event handlers of one of the moments: the files for it, in the order they were found
static void script_runner_event(const char *event) {
    const char *a = !strcmp(event, "postloadgame")     ? "gl"
                    : !strcmp(event, "newgame")        ? "ng"
                    : !strcmp(event, "savegame")       ? "sg"
                    : !strcmp(event, "exittomainmenu") ? "xm"
                    : !strcmp(event, "exitgame")       ? "xg"
                                                       : NULL;
    if (!a || !nrunner_scripts) return;
    const char *b = !strcmp(a, "gl") || !strcmp(a, "ng") ? "ln" : !strcmp(a, "xg") ? "gx" : "";
    for (int i = 0; i < nrunner_scripts; i++)
        if (!strcmp(runner_scripts[i].on, a) || !strcmp(runner_scripts[i].on, b)) {
            if (getenv("FME_EVENT_TRACE")) fx->log("script runner: %s (%s)", runner_scripts[i].name, event);
            runner_run(&runner_scripts[i]);
        }
}
uint32_t fme_host_exec(FMEExecute fn, const char *name);   // fme.c
// GetSecondsPassed inside a called script: the game works it out from the timers of the script being run by its own
// runner, which a script called from here doesn't have (it gave 0, so every timer in a callback stood still). There
// it is the time since the last frame, in game time.
double fme_frame_seconds;   // fme_jip.c sets it each frame
static uint32_t seconds_orig;
static int c_secondspassed(const FMECall *c, double *r) {
    if (nframes) {
        *r = fme_frame_seconds;
        return 1;
    }
    uint32_t res = gcalloc(1, 8), a[8] = {c->params, c->script_data, c->this_obj, c->containing_obj,
                                          c->script, c->locals,      res,         c->opcode_offset_ptr};
    int ok = (int)(fx->call(seconds_orig, 8, a) & 0xff);
    *r = rdsd(res);
    gfree(res);
    return ok;
}
static void udf_init(void) {
    extern int fme_game_mapped;
    if (!fme_game_mapped) return;   // the launcher's compatibility scan looks commands up with no game loaded
    static int done;
    if (done) return;
    done = 1;
    for (uint16_t op = 0x1000; op < 0x1280; op++) {
        uint32_t e = 0x21000000u + (uint32_t)(op - 0x1000) * 40, nm = rds32(e);
        if (nm && !strcasecmp((const char *)gp(nm), "GetSecondsPassed")) {
            seconds_orig = rds32(e + 0x18);
            wrs32(e + 0x18, fme_host_exec(c_secondspassed, "GetSecondsPassed"));
            break;
        }
    }
    uint32_t e = FNV_BLOCK_TABLE + 0x0d * 40;
    wrs16(e + 0x10, 0);
    wrs32(e + 0x18, fme_host_exec(b_function, "Function block"));
    uint32_t fme_block_parser(void);
    wrs32(e + 0x1c, fme_block_parser());   // its { parameters } (fme_compile.c)
    // the name the compiler knows it by, and a parameter list (the compiler calls a block's parser only when it has one)
    wrs32(e, gstrdup("Function"));
    wrs32(e + 4, gstrdup(""));
    {
        uint32_t p1 = gcalloc(1, 12);
        wrs32(p1, gstrdup("parameters"));
        wrs32(p1 + 4, 0);
        wrs32(p1 + 8, 1);
        wrs16(e + 0x12, 1);
        wrs32(e + 0x14, p1);
    }
}

FMEExecute nvse_expr_lookup(const char *name) {
    fx = fme_api();
    udf_init();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"CallAfterSeconds", c_callafterseconds},
        {"testexpr", c_testexpr},
        {"MatchesAnyOf", c_matchesanyof},
        {"TernaryUDF", c_ternaryudf},
        {"ForEachInList", c_foreachinlist},
        {"PrintVar", c_printvar},
        {"DebugPrintVar", c_debugprintvar},
        {"ListGetSaveBakedObjectCount", c_listsavebaked},
        {"GetNumLevSaveBakedItems", c_levsavebaked},
        {"GetConsoleOutputFilename", c_consoleoutfile},
        {"HasConsoleOutputFilename", c_hasconsoleoutfile},
        {"FireChallenge", c_firechallenge},
        {"GetDoorSound", c_getdoorsound},
        {"SetModelPath", c_setmodelpath},
        {"SetTexturePath", c_settexturepath},
        {"GetRawFormIDString", c_rawformidstring},
        {"sv_Percentify", c_sv_percentify},
        {"GetFalloutDirectory", c_falloutdirectory},
        {"GetModLocalData", c_getmodlocaldata},
        {"SetModLocalData", c_setmodlocaldata},
        {"ModLocalDataExists", c_modlocaldataexists},
        {"RemoveModLocalData", c_removemodlocaldata},
        {"GetAllModLocalData", c_getallmodlocaldata},
        {"GetUserTime", c_getusertime},
        {"GetSelfAlt", c_getselfalt},
        {"GetSelfAlt_OLD", c_getselfalt},
        {"PluginVersion", c_pluginversion},
        {"PrintF", c_printf},
        {"PrintDebugF", c_printdebugf},
        {"CallForSeconds", c_callforseconds},
        {"CallWhile", c_callwhile},
        {"CallWhen", c_callwhen},
        {"CallWhilePerSeconds", c_callwhileperseconds},
        {"CallAfterSeconds_OLD", c_callafterseconds_old},
        {"CallForSeconds_OLD", c_callforseconds_old},
        {"CallWhile_OLD", c_callwhile_old},
        {"CallWhen_OLD", c_callwhen_old},
        {"ar_Filter", c_ar_filter},
        {"ar_MapTo", c_ar_mapto},
        {"ar_Any", c_ar_any},
        {"ar_All", c_ar_all},
        {"ar_CountWhere", c_ar_countwhere},
        {"ar_FindWhere", c_ar_findwhere},
        {"ar_ForEach", c_ar_foreach2},
        {"ar_Count", c_ar_count},
        {"ar_Exists", c_ar_exists},
        {"ar_GetNth", c_ar_getnth},
        {"ar_Generate", c_ar_generate},
        {"ar_Init", c_ar_init},
        {"ar_Unique", c_ar_unique},
        {"ar_Cat", c_ar_cat},
        {"ar_DeepEquals", c_ar_deepequals},
        {"ar_Packed", c_ar_packed},
        {"ar_Next", c_ar_next},
        {"ar_Prev", c_ar_prev},
        {"ar_CustomSort", c_ar_customsort},
        {"sv_Trim", c_sv_trim},
        {"CallAfterFrames", c_callafterframes},
        {"ar_Sort", c_ar_sort},
        {"ar_SortAlpha", c_ar_sortalpha},
        {"sv_Split", c_sv_split},
        {"Let", c_let},
        {"eval", c_eval},
        {"while", c_while},
        {"ForEach", c_foreach},
        {"loop", c_loop},
        {"continue", c_continue},
        {"break", c_break},
        {"ar_Size", c_ar_size},
        {"ar_HasKey", c_ar_haskey},
        {"ar_Find", c_ar_find},
        {"ar_Append", c_ar_append},
        {"ar_Erase", c_ar_erase},
        {"ar_Keys", c_ar_keys},
        {"ar_List", c_ar_list},
        {"ar_Map", c_ar_map},
        {"ar_Range", c_ar_range},
        {"ar_Insert", c_ar_insert},
        {"ar_InsertRange", c_ar_insertrange},
        {"ar_Resize", c_ar_resize},
        {"ar_Copy", c_ar_copy},
        {"ar_DeepCopy", c_ar_deepcopy},
        {"ar_First", c_ar_first},
        {"ar_Last", c_ar_last},
        {"ar_BadNumericIndex", c_ar_badnum},
        {"ar_BadStringIndex", c_ar_badstr},
        {"ar_Dump", c_ar_dump},
        {"ar_DumpF", c_ar_dumpf},
        {"ValidateRegex", c_validateregex},
        {"CreateFormList", c_createformlist},
        {"sv_Destruct", c_sv_destruct},
        {"ToString", c_tostring},
        {"ToNumber", c_tonumber},
        {"TypeOf", c_typeof},
        {"Call", c_call},
        {"Function", c_function},
        {"SetFunctionValue", c_setfnvalue},
        {"SetEventHandler", c_seteventhandler},
        {"RemoveEventHandler", c_removeeventhandler},
        {"DispatchEvent", c_dispatchevent},
        {"SetEventHandlerAlt", c_seteventhandleralt},
        {"ForEachAlt", c_foreachalt},
        {"Jmp", c_jmp},
        {"Jmp_If_True", c_jmp_if_true},
        {"Jmp_If_False", c_jmp_if_false},
        {"@PushExecutionContext", c_push_context},
        {"@PopExecutionContext", c_pop_context},
        {"CompileScript", c_compilescript},
        {"DispatchEventAlt", c_dispatcheventalt},
        {"DumpEventHandlers", c_dumpeventhandlers},
        {"GetEventHandlers", c_geteventhandlers},
        {"IsEventHandlerFirst", c_iseventhandlerfirst},
        {"IsEventHandlerLast", c_iseventhandlerlast},
        {"GetHigherPriorityEventHandlers", c_higherhandlers},
        {"GetLowerPriorityEventHandlers", c_lowerhandlers},
        {"Print", c_print},
        {"Assert", c_assert},
        {"PrintDebug", c_print},
        {"sv_ToUpper", c_sv_toupper},
        {"sv_ToLower", c_sv_tolower},
        {"Ternary", c_ternary},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcasecmp(t[i].n, name)) return t[i].f;
    return NULL;
}

// ---- string arguments given as expressions ----
// NVSE lets any command's string argument be an expression (a string variable, "a" + $b...): compiled as the length
// 0xFFFF followed by an expression. The game's own argument reader (Script::ParseParameters, its string case at
// 0x5add6e) knows nothing of that, so two hooks around that case stand in: the first evaluates the expression and
// points the reader at a scratch copy (length, text) of the result; the second, where the case ends (0x5addf4), puts
// the script data and the offset past the expression back. Frame: [ebp+0xc] data, [ebp+0x10] offset pointer,
// [ebp+0x14] reference, [ebp+0x18] container, [ebp+0x1c] script, [ebp+0x20] variables.
static struct {
    uint32_t data, next, scratch;
    int on;
} sarg;
void fme_string_arg(CPU *c) {
    uint32_t data = rds32(c->ebp + 0xc), offp = rds32(c->ebp + 0x10), off = rds32(offp);
    if (rds16(data + off) != 0xFFFF) {
        // A plain string that starts with '$' names one of the script's string variables ("$sText", how NVSE's
        // compiler passes a string variable to a command with an ordinary string parameter): its text is used. A
        // name that is no variable of the script stays as written.
        uint32_t len = rds16(data + off), script = rds32(c->ebp + 0x1c), locals = rds32(c->ebp + 0x20);
        if (len < 2 || len > 255 || rds8(data + off + 2) != '$' || !script || !locals) return;
        char name[256];
        memcpy(name, gp(data + off + 3), len - 1);
        name[len - 1] = 0;
        uint32_t vi = 0;
        for (uint32_t n = script + 0x4c; n && !vi; n = rds32(n + 4)) {
            uint32_t v = rds32(n), nm = v ? rds32(v + 0x18) : 0;
            if (nm && !strcasecmp((const char *)gp(nm), name)) vi = v;
        }
        uint32_t var = vi ? find_var(locals, rds32(vi)) : 0;
        if (!var) return;
        const char *t = fme_str_get((uint32_t)rdsd(var + 8));
        if (!t) t = "";
        size_t l = strlen(t);
        if (l > 510) l = 510;
        uint32_t scratch = gmalloc((uint32_t)l + 4);
        wrs16(scratch, (uint16_t)l);
        memcpy(gp(scratch + 2), t, l);
        sarg.data = data;
        sarg.next = off + 2 + len;
        sarg.scratch = scratch;
        sarg.on = 1;
        wrs32(c->ebp + 0xc, scratch);
        wrs32(offp, 0);
        return;
    }
    if (!fx) fx = fme_api();
    FMECall call = {
        0, data, rds32(c->ebp + 0x14), rds32(c->ebp + 0x18), rds32(c->ebp + 0x1c), rds32(c->ebp + 0x20), offp, 0, c};
    CPU saved = *c;
    Ctx x = ctx_of(&call);
    uint32_t at = off + 2;
    EV e = eval_at(&x, &at, 0);
    char *s = x.err ? strdup("") : to_text(&e);
    ev_free(&e);
    *c = saved;
    size_t l = strlen(s);
    if (l > 510) l = 510;
    uint32_t scratch = gmalloc((uint32_t)l + 4);
    wrs16(scratch, (uint16_t)l);
    memcpy(gp(scratch + 2), s, l);
    free(s);
    sarg.data = data;
    sarg.next = at;
    sarg.scratch = scratch;
    sarg.on = 1;
    wrs32(c->ebp + 0xc, scratch);
    wrs32(offp, 0);
}
void fme_string_arg_done(CPU *c) {
    if (!sarg.on) return;
    sarg.on = 0;
    wrs32(c->ebp + 0xc, sarg.data);
    wrs32(rds32(c->ebp + 0x10), sarg.next);
    gfree(sarg.scratch);
}

// hooks.txt, Script::ParseParameters' entry (cdecl: parameters, data, offset pointer, reference, container, script,
// variables, then an output pointer per argument). Nonzero: the call was done here on rewritten arguments (eax and
// the offset set) and the function is to return at once.
// the variable an expression argument names (for a script-variable parameter): its address, or 0
uint32_t fme_eval_var_at(const FMECall *c, uint32_t off) {
    Ctx x = ctx_of(c);
    uint32_t o = off;
    EV v = eval_at(&x, &o, 1);
    uint32_t var = v.t == T_VAR ? v.var : 0;
    ev_free(&v);
    return var;
}
#define FNV_PARSE_PARAMS2 0x005accb0u
int fme_parse_params(CPU *c) {
    uint32_t sp = c->esp, params = rds32(sp + 4), data = rds32(sp + 8), offp = rds32(sp + 0xc),
             script = rds32(sp + 0x18);
    if (!params || data < 0x10000 || offp < 0x10000 || script < 0x10000 || !fx) return 0;
    uint32_t off = rds32(offp);
    uint16_t raw_n = rds16(data + off);
    int whole_expr = (raw_n == 0xFFFF);
    int n = whole_expr ? (int)rds8(data + off + 2) : (int)(int16_t)raw_n;
    if (whole_expr && n == 0) {
        wrs32(offp, off + 3);
        c->eax = 1;
        return 1;
    }
    if (n <= 0 || n > 32) return 0;
    // quick look: a marker can only be there if the bytes FF FF occur in the arguments at all
    FMECall call = {params, data, rds32(sp + 0x10), rds32(sp + 0x14), script, rds32(sp + 0x1c), offp, 0, c};
    Ctx x = ctx_of(&call);
    TempRefs tr = {0};
    uint32_t end = 0;
    CPU saved = *c;
    uint32_t ex = expand_args(&x, params, off, &tr, &end);
    if (!ex) {
        extern int fme_trace_gate;
        if (fme_trace_gate && getenv("FME_TRACE_VAR"))
            fx->log("trace: arguments not expanded: script %08X offset %u, error %d, count %d", rds32(script + 0xc),
                    off, x.err, n);
        *c = saved;
        return 0;
    }
    uint32_t so = gcalloc(1, 4), a[7 + 32] = {params, ex, so, call.this_obj, call.containing_obj, script, call.locals};
    for (int i = 0; i < n; i++)
        a[7 + i] = rds32(sp + 0x20 + 4u * (uint32_t)i);
    uint32_t ok = fx->call(FNV_PARSE_PARAMS2, 7 + n, a) & 0xff;
    for (int k = 1; !ok && k < 3; k++) {   // a stand-in the parameter's type refused: the next one
        int any = 0;
        for (int i = 0; i < n && i < 32; i++)
            if (null_arg[i] && null_idx[i][k]) {
                wrs16(ex + null_pos[i], null_idx[i][k]);
                any = 1;
            }
        if (!any) break;
        wrs32(so, 0);
        ok = fx->call(FNV_PARSE_PARAMS2, 7 + n, a) & 0xff;
    }
    for (int i = 0; ok && i < n && i < 32; i++)
        if (null_arg[i] && a[7 + i] >= 0x10000) wrs32(a[7 + i], 0);
    ref_index_done(&x, &tr);
    gfree(ex);
    gfree(so);
    *c = saved;
    c->eax = ok;
    wrs32(offp, end);
    return 1;
}

// Expression-compiled commands used by AguaFria and Goodies.
int fme_stew_val(const FMECall *c, double *r) {
    double fme_tweak_value(char *);
    ARGS(1, 0);
    if (na == 1 && a[0].t == T_STR) *r = fme_tweak_value(a[0].s);
    DONE;
}
int fme_read_json(const FMECall *c, double *r) {
    Val fme_json_pointer(const char *, const char *, uint8_t);
    int wanted = side_want;
    side_want = 0;
    ARGS(5, 0);
    if (na && a[0].t == T_STR && (na < 3 || to_num(&a[2]) == 0)) {
        Val v = fme_json_pointer(a[0].s, na > 1 && a[1].t == T_STR ? a[1].s : "", x.mod);
        give(&x, r, ev_of_val(&v), wanted);
        if (v.type == V_STR) free(v.s);
    }
    DONE;
}
int fme_list_add_array(const FMECall *c, double *r) {
    int fme_list_add_form(uint32_t, uint32_t, int, int);
    ARGS(4, 0);
    *r = 0;
    if (na >= 2 && a[0].t == T_FORM && a[1].t == T_ARR) {
        Arr *ar = fme_arr(a[1].arr);
        int idx = na > 2 ? (int)to_num(&a[2]) : -1;
        int check_dup = na > 3 ? (to_num(&a[3]) != 0) : 1;
        int added = 0;
        uint32_t list = a[0].form ? fx->lookup_form(a[0].form) : 0;
        for (int i = 0; list && ar && i < ar->n; i++) {
            if (ar->el[i].v.type == V_FORM && ar->el[i].v.form) {
                uint32_t form = fx->lookup_form(ar->el[i].v.form);
                if (form && fme_list_add_form(list, form, idx >= 0 ? idx + added : -1, check_dup) >= 0)
                    added++;
            }
        }
        *r = added;
    }
    DONE;
}
