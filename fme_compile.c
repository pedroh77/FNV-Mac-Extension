// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// FME's script compiler for NVSE expressions: Let, eval, Print, the array and string commands and every other command
// NVSE compiles with its own parser (kind 1 in nvse_cmds.inc), written as the game's compiler meets them. The game's
// own compiler reads the line, finds the command and calls its parse function (the command table's +0x1c, cdecl:
// parameter count, parameters, line buffer, script buffer); this is that function. It writes the format fme_expr.c
// runs: an argument count, then per argument a 16-bit length (its own two bytes included) and the tokens in postfix
// order (numbers B/I/L/Z, strings S, variables V, forms R, globals G, commands X, operators by NVSE's numbering).
//
// The language as NVSE's documentation describes it: operators and their precedence (:= 2, || 5, && 7, : 9, == != 13,
// > < >= <= 15, | 16, & 17, << >> 18, + - 19, * / % 21, ^ 23, unary - $ # * & 25, ! ~ 27, [ ] . -> 90, :: 3), a
// command's arguments inside an expression being operands (ar_Size a == 3 is (ar_Size a) == 3), at the start of a
// line whole expressions. Commands that take the game's own parameters, inside an expression, get each argument as
// an expression marked 0xFFFF (fme_expr.c expand_args reads both forms).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
uint32_t fme_component(uint32_t form, const char *cls);   // fme_nvse_forms.c
uint32_t fme_edid_find(const char *edid);                 // fme_script.c
int fme_nvse_kind(uint16_t op);                           // fme_nvse.c
extern int fme_game_mapped;                               // fme.c: set once the game's memory exists
static const FMEInterface *fx;
int fme_source_compile;   // a source script is being compiled (fme_script.c)

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_GLOB = 6, FT_QUST = 71, FT_REFR = 58, FT_LAST_REF = 64 };

// the line buffer (ScriptLineBuffer) and the script buffer (the compile state)
#define LB_TEXT 0x004u
#define LB_LEN 0x204u
#define LB_POS 0x208u
#define LB_DATA 0x20cu
#define LB_DLEN 0x40cu
#define SB_VARS 0x3cu   // BSSimpleList<VariableInfo*>: id +0, type +0x10, name (BSString) +0x18
#define SB_REFS 0x44u   // BSSimpleList<ScriptReferencedObject*>: name (BSString) +0, form +8, variable id +0xc
#define SB_SCRIPT 0x4cu
#define FNV_SCRIPT_ERROR 0x005aea90u   // ScriptCompiler::ScriptError(compileState, fmt, ...) (cdecl)
#define FNV_BSSTRING_SET 0x004037f0u   // BSString::Set(text, 0) (thiscall)
#define CMD_TABLE 0x21000000u
#define CMD_COUNT 0x7000u

// ---- declared types (the translator records int / string_var / array_var / ref, which the game's own compiler
// stores as long or ref) ----
static struct {
    char name[64];
    int type;
} decl[1024];
static int ndecl;
void fme_compile_types_reset(void) {
    ndecl = 0;
}
void fme_compile_type(const char *name, int type) {
    for (int i = 0; i < ndecl; i++)
        if (!strcasecmp(decl[i].name, name)) {
            decl[i].type = type;
            return;
        }
    if (ndecl < 1024) {
        snprintf(decl[ndecl].name, 64, "%s", name);
        decl[ndecl++].type = type;
    }
}
static int decl_type(const char *name) {
    for (int i = 0; i < ndecl; i++)
        if (!strcasecmp(decl[i].name, name)) return decl[i].type;
    return -1;
}

// ---- output ----
typedef struct {
    uint8_t b[1024];
    int n;
} Buf;
typedef struct {
    uint32_t sb;           // the script buffer
    const char *s, *end;   // the text
    const char *p;
    int err;
    char msg[200];
    int cmd_tail;   // the last thing parsed was a command and its arguments
    int moved;      // the text is no longer the line's (a lambda took the lines after it)
} P;
static void put(P *x, Buf *o, const void *d, int n) {
    if (o->n + n > (int)sizeof o->b) {
        x->err = 1;
        snprintf(x->msg, sizeof x->msg, "expression too long");
        return;
    }
    memcpy(o->b + o->n, d, (size_t)n);
    o->n += n;
}
static void put8(P *x, Buf *o, uint8_t v) {
    put(x, o, &v, 1);
}
static void put16(P *x, Buf *o, uint16_t v) {
    put(x, o, &v, 2);
}
static void put32(P *x, Buf *o, uint32_t v) {
    put(x, o, &v, 4);
}
static void error(P *x, const char *fmt, const char *a) {
    if (!x->err) {
        x->err = 1;
        snprintf(x->msg, sizeof x->msg, fmt, a);
    }
}

// ---- the tokenizer ----
enum { K_END, K_NUM, K_STR, K_NAME, K_OP };
typedef struct {
    int k;
    double n;
    int is_int;
    char s[512];
    int op;
    const char *at;
} Tok;
static const struct {
    const char *sym;
    int op, prec, unary;
} ops
    [] =
        {
            // longest first
            {":=", 0, 2, 0},   {"+=", 28, 2, 0},  {"*=", 29, 2, 0},  {"/=", 30, 2, 0}, {"^=", 31, 2, 0},
            {"-=", 32, 2, 0},  {"|=", 41, 2, 0},  {"&=", 42, 2, 0},  {"%=", 43, 2, 0}, {"||", 1, 5, 0},
            {"&&", 2, 7, 0},   {"==", 4, 13, 0},  {"!=", 5, 13, 0},  {">=", 8, 15, 0}, {"<=", 9, 15, 0},
            {"<<", 12, 18, 0}, {">>", 13, 18, 0}, {"->", 35, 90, 0}, {"::", 36, 3, 0}, {"<-", 26, 2, 0},
            {"=", 0, 2, 0},   // inside an expression a single = assigns, like := (JAM: "iInventory = iRefresh = 1" compiles to two operator 0)
            {":", 3, 9, 0},    {">", 6, 15, 0},   {"<", 7, 15, 0},   {"|", 10, 16, 0}, {"&", 11, 17, 0},
            {"+", 14, 19, 0},  {"-", 15, 19, 0},  {"*", 16, 21, 0},  {"/", 17, 21, 0}, {"%", 18, 21, 0},
            {"^", 19, 23, 0},  {"!", 21, 27, 1},  {"~", 44, 27, 1},  {"$", 27, 25, 1}, {"#", 33, 25, 1},
            {"(", 22, 0, 0},   {")", 23, 0, 0},   {"[", 24, 90, 0},  {"]", 25, 0, 0},  {"{", 38, 0, 0},
            {"}", 39, 0, 0},   {".", 40, 90, 0},  {",", 99, 0, 0},
};
#define NOPS (int)(sizeof ops / sizeof ops[0])
static void skip_ws(P *x) {
    while (x->p < x->end && (*x->p == ' ' || *x->p == '\t' || *x->p == '\r' || *x->p == '\n'))
        x->p++;
}
static Tok next(P *x) {   // reads one token
    Tok t;
    memset(&t, 0, sizeof t);
    skip_ws(x);
    t.at = x->p;
    if (x->p >= x->end || *x->p == ';') {
        t.k = K_END;
        return t;
    }
    const char *p = x->p;
    if (*p == '"') {
        p++;
        size_t n = 0;
        while (p < x->end && *p != '"') {
            if (n + 1 < sizeof t.s) t.s[n++] = *p;
            p++;
        }
        if (p < x->end)
            p++;
        else
            error(x, "a string without its closing quote%s", "");
        t.s[n] = 0;
        t.k = K_STR;
        x->p = p;
        return t;
    }
    if (isdigit((unsigned char)*p) || (*p == '.' && p + 1 < x->end && isdigit((unsigned char)p[1]))) {
        const char *q = p;
        int hexform = 0;
        while (q < x->end && (isalnum((unsigned char)*q) || *q == '.' || *q == '_'))
            q++;
        size_t len = (size_t)(q - p);
        char w[64];
        snprintf(w, sizeof w, "%.*s", (int)(len < 63 ? len : 63), p);
        int is0x = w[0] == '0' && (w[1] == 'x' || w[1] == 'X');
        for (size_t i = 0; i < len && i < sizeof w - 1 && !is0x; i++)
            if (isalpha((unsigned char)w[i]) && !(i == 1 && (w[1] == 'x' || w[1] == 'X')) &&
                !((w[i] == 'e' || w[i] == 'E') && 0))
                hexform = 1;
        if (hexform) {
            t.k = K_NAME;
            snprintf(t.s, sizeof t.s, "%s", w);
            x->p = q;
            return t;
        }   // a form ID: 0003307F
        char *e;
        t.n = (w[0] == '0' && (w[1] == 'x' || w[1] == 'X')) ? (double)strtoul(w, &e, 16) : strtod(w, &e);
        t.is_int = !strchr(w, '.');
        t.k = K_NUM;
        x->p = q;
        return t;
    }
    if (isalpha((unsigned char)*p) || *p == '_') {
        const char *q = p;
        while (q < x->end && (isalnum((unsigned char)*q) || *q == '_'))
            q++;
        t.k = K_NAME;
        snprintf(t.s, sizeof t.s, "%.*s", (int)(q - p), p);
        x->p = q;
        return t;
    }
    for (int i = 0; i < NOPS; i++) {
        size_t l = strlen(ops[i].sym);
        if ((size_t)(x->end - p) >= l && !strncmp(p, ops[i].sym, l)) {
            t.k = K_OP;
            t.op = i;
            x->p = p + l;
            return t;
        }
    }
    error(x, "unexpected character '%.1s'", p);
    t.k = K_END;
    return t;
}
static Tok peek(P *x) {
    const char *save = x->p;
    int e = x->err;
    Tok t = next(x);
    x->p = save;
    x->err = e;
    return t;
}

// ---- names ----
static const char *bsstr(uint32_t s) {
    uint32_t p = rds32(s);
    return p ? (const char *)gp(p) : "";
}
typedef struct {
    uint32_t var;
    int type;
    uint16_t id;
} VarQ;
static int var_type_of(P *x, uint32_t vi, const char *name, uint32_t refs) {
    int d = refs == 0 ? decl_type(name) : -1;
    if (d >= 0) return d;
    uint32_t id = rds32(vi);
    for (uint32_t n = refs ? refs : x->sb + SB_REFS; n; n = rds32(n + 4)) {
        uint32_t r = rds32(n);
        if (r && rds32(r + 0xc) == id && id) return 4;
    }
    return rds8(vi + 0x10) == 1 ? 1 : 0;
}
static int find_local(P *x, const char *name, VarQ *q) {   // a variable of the script being compiled
    for (uint32_t n = x->sb + SB_VARS; n; n = rds32(n + 4)) {
        uint32_t v = rds32(n);
        if (!v) continue;
        if (!strcasecmp(bsstr(v + 0x18), name)) {
            q->var = v;
            q->id = (uint16_t)rds32(v);
            q->type = var_type_of(x, v, name, 0);
            return 1;
        }
    }
    return 0;
}
static int find_script_var(P *x, uint32_t script, const char *name,
                           VarQ *q) {   // another script's (quest.var, ref.var)
    for (uint32_t n = script + 0x4c; n; n = rds32(n + 4)) {
        uint32_t v = rds32(n);
        if (!v) continue;
        if (!strcasecmp(bsstr(v + 0x18), name)) {
            q->var = v;
            q->id = (uint16_t)rds32(v);
            int fme_declared_type(uint32_t script, const char *name);
            int dt = fme_declared_type(script, name);
            q->type = dt >= 0 ? dt : var_type_of(x, v, "", script + 0x44);
            return 1;
        }
    }
    return 0;
}
static int in_edid_lookup;
static uint32_t form_by_name(const char *w) {
    if (!strcasecmp(w, "player") || !strcasecmp(w, "playerref")) return fx->lookup_form(0x14);
    size_t l = strlen(w);
    // Source files also use unpadded hexadecimal IDs such as ced89.
    // Prefer an existing editor ID for short, ambiguous names.
    if (l < 8) {
        uint32_t id = fme_edid_find(w);
        if (id) return fx->lookup_form(id);
    }
    int hex = l >= 4 && l <= 8;
    for (size_t i = 0; i < l && hex; i++)
        if (!isxdigit((unsigned char)w[i])) hex = 0;
    if (hex) {
        uint32_t f = fx->lookup_form((uint32_t)strtoul(w, NULL, 16));
        if (f) return f;
    }
    if (l >= 8) {
        uint32_t id = fme_edid_find(w);
        if (id) return fx->lookup_form(id);
    }
    // Fall back to the engine's own EditorID table (handles built-in forms like UMON and BobbyPin).
    if (!fme_game_mapped) return 0;
    uint32_t g = gstrdup(w);
    uint32_t f = 0;
    if (g) {
        in_edid_lookup = 1;
        f = fx->call(0x00483a00u, 1, &g);
        in_edid_lookup = 0;
        gfree(g);
    }
    return f;
}
static uint16_t ref_index(P *x, uint32_t form,
                          const char *name) {   // the form in the script's reference list (1-based)
    uint16_t i = 0;
    uint32_t last = 0;
    for (uint32_t n = x->sb + SB_REFS; n; n = rds32(n + 4)) {
        uint32_t r = rds32(n);
        last = n;
        if (!r) break;
        i++;
        if (rds32(r + 8) == form && rds32(r + 0xc) == 0) return i;
    }
    uint32_t r = gcalloc(1, 0x10), nm = gstrdup(name), z[2] = {nm, 0};
    fx->call_this(FNV_BSSTRING_SET, r, 2, z);
    gfree(nm);
    wrs32(r + 8, form);
    if (last && !rds32(last))
        wrs32(last, r);
    else {
        uint32_t node = gcalloc(1, 8);
        wrs32(node, r);
        if (last) wrs32(last + 4, node);
    }
    wrs32(x->sb + 0x2c,
          rds32(x->sb + 0x2c) + 1);   // the header's reference count (the compiler reads entries up to it)
    return (uint16_t)(i + 1);
}
int fme_nvse_kind_of(const char *name);
int fme_plugin_has(const char *name);
const char *fme_optional_signature(const char *);
typedef struct {
    uint16_t op;
    uint32_t entry;
    int kind, np, needs_ref, unknown;
} CmdQ;
static int find_cmd(const char *name, CmdQ *q) {
    static char **names;
    static uint16_t *opsv;
    static int n;
    if (!names) {
        names = calloc(2 * CMD_COUNT, sizeof *names);
        opsv = calloc(2 * CMD_COUNT, sizeof *opsv);
        for (uint32_t i = 0; i < CMD_COUNT; i++) {
            uint32_t e = CMD_TABLE + 40 * i, nm = rds32(e), sh = rds32(e + 4);
            if (!rds32(e + 0x18)) continue;
            if (nm && *(const char *)gp(nm)) {
                names[n] = strdup((const char *)gp(nm));
                opsv[n++] = (uint16_t)(0x1000 + i);
            }
            if (sh && *(const char *)gp(sh)) {
                names[n] = strdup((const char *)gp(sh));
                opsv[n++] = (uint16_t)(0x1000 + i);
            }
        }
    }
    for (int i = 0; i < n; i++)
        if (!strcasecmp(names[i], name)) {
            q->op = opsv[i];
            q->entry = CMD_TABLE + 40u * (uint32_t)(opsv[i] - 0x1000);
            q->kind = fme_nvse_kind(q->op);
            q->np = rds16(q->entry + 0x12);
            q->needs_ref = rds16(q->entry + 0x10) != 0;
            q->unknown =
                q->op >= 0x1400 && fme_nvse_kind_of(names[i]) < 0 && !fme_plugin_has(names[i]) && !fme_optional_signature(names[i]) && q->op < 0x7f00;
            return 1;
        }
    return 0;
}

// ---- the parser: postfix out as it goes ----
static void expression(P *x, Buf *o, int minprec);
static void postfix(P *x, Buf *o, int operands);
static int operand_starts(P *x) {   // can the next token begin an operand (a new argument)?
    Tok t = peek(x);
    if (t.k == K_NUM || t.k == K_STR || t.k == K_NAME) return 1;
    if (t.k == K_OP) {
        int op = ops[t.op].op;
        return op == 22 || op == 21 || op == 44 || op == 27 || op == 33;
    }
    return 0;
}
static void number(P *x, Buf *o, double n, int is_int) {
    if (is_int && n >= 0 && n <= 255) {
        put8(x, o, 'B');
        put8(x, o, (uint8_t)n);
    } else if (is_int && n >= 0 && n <= 65535) {
        put8(x, o, 'I');
        put16(x, o, (uint16_t)n);
    } else if (is_int && n >= 0 && n <= 4294967295.0) {
        put8(x, o, 'L');
        put32(x, o, (uint32_t)n);
    } else {
        put8(x, o, 'Z');
        put(x, o, &n, 8);
    }
}
static void args_expr(P *x, Buf *o, int operands, int max);
static void args_map(P *x, Buf *o, int max);
static void number(P *x, Buf *o, double n, int is_int);
static int operand_starts(P *x);
// one argument in the game's own parameter format, from a plain word, number or string: a form 'r' + its reference
// index, a number 'n' (integer) or 'z' (double), a variable 's' / 'f' + its id, a global 'G' + its reference index, a
// string its length and text, an axis its letter. 0: not something that format holds (the caller writes an expression).
int fme_is_ref_param(uint32_t type);                                   // fme_expr.c
uint32_t fme_default_parse(void);                                      // fme.c
static uint16_t ref_index_var(P *x, const char *name, uint16_t id) {   // a ref variable's entry in the reference list
    uint16_t i = 0;
    uint32_t last = 0;
    for (uint32_t n = x->sb + SB_REFS; n; n = rds32(n + 4)) {
        uint32_t r = rds32(n);
        last = n;
        if (!r) break;
        i++;
        if (rds32(r + 0xc) == id) return i;
    }
    uint32_t r = gcalloc(1, 0x10), nm = gstrdup(name), z[2] = {nm, 0};
    fx->call_this(FNV_BSSTRING_SET, r, 2, z);
    gfree(nm);
    wrs32(r + 0xc, id);
    if (last && !rds32(last))
        wrs32(last, r);
    else {
        uint32_t node = gcalloc(1, 8);
        wrs32(node, r);
        if (last) wrs32(last + 4, node);
    }
    wrs32(x->sb + 0x2c, rds32(x->sb + 0x2c) + 1);
    return (uint16_t)(i + 1);
}
static int vanilla_arg(P *x, uint32_t param, const Tok *one, const char *start, const char *after, Buf *out) {
    uint32_t t = rds32(param + 4);
    VarQ v;
    if (t == 0) {
        if (one->k == K_STR) {
            put16(x, out, (uint16_t)strlen(one->s));
            put(x, out, one->s, (int)strlen(one->s));
            return 1;
        }
        if (one->k == K_NAME && find_local(x, one->s, &v)) return 0;   // a string variable: an expression
        put16(x, out, (uint16_t)(after - start));
        put(x, out, start, (int)(after - start));
        return 1;
    }
    if (fme_is_ref_param(t)) {
        if (one->k == K_STR) {   // a form ID in quotes ("0003307F"), as batch and result scripts write forms
            uint32_t f = form_by_name(one->s);
            if (!f) return 0;
            put8(x, out, 'r');
            put16(x, out, ref_index(x, f, one->s));
            return 1;
        }
        if (one->k != K_NAME) return 0;
        if (find_local(x, one->s, &v)) {
            if (v.type != 4) return 0;
            put8(x, out, 'r');
            put16(x, out, ref_index_var(x, one->s, v.id));
            return 1;
        }
        uint32_t f = form_by_name(one->s);
        if (!f) return 0;
        put8(x, out, 'r');
        put16(x, out, ref_index(x, f, one->s));
        return 1;
    }
    if (t == 0x2d) {   // NVSE output variable, not a parameter the game's compiler understands
        if (one->k != K_NAME || !find_local(x, one->s, &v)) return 0;
        put8(x, out, v.type == 1 ? 's' : 'f');
        put16(x, out, v.id);
        return 1;
    }
    if (t == 1 || t == 2 || t == 23) {
        if (one->k == K_NUM) {
            if (t == 2 || !one->is_int) {
                put8(x, out, 'z');
                put(x, out, &one->n, 8);
            } else {
                int32_t n = (int32_t)(int64_t)one->n;
                put8(x, out, 'n');
                put(x, out, &n, 4);
            }
            return 1;
        }
        if (one->k != K_NAME) return 0;
        if (find_local(x, one->s,
                       &v)) {   // a string variable: its number (the old sv_ commands take the variable itself)
            if (v.type > 2) return 0;
            put8(x, out, v.type == 0 ? 'f' : 's');
            put16(x, out, v.id);
            return 1;
        }
        uint32_t f = form_by_name(one->s);
        if (f && FORM_TYPE(f) == FT_GLOB) {
            put8(x, out, 'G');
            put16(x, out, ref_index(x, f, one->s));
            return 1;
        }
        return 0;
    }
    if (t == 8) {
        if (one->k != K_NAME || one->s[1]) return 0;
        put8(x, out, (uint8_t)toupper((unsigned char)one->s[0]));
        return 1;
    }
    // the game's named values (actor values, animation groups, form types...): its own parser knows the names
    uint32_t lb = gcalloc(1, 0x420);
    size_t n = (size_t)(after - start);
    if (n > 0x1ff) n = 0x1ff;
    memcpy(gp(lb + LB_TEXT), start, n);
    wrs32(lb + LB_LEN, (uint32_t)n);
    uint32_t a[4] = {1, param, lb, x->sb};
    int ok = (int)(fx->call(fme_default_parse(), 4, a) & 0xff);
    uint32_t dl = rds32(lb + LB_DLEN);
    if (ok && dl > 2 && dl < 512)
        put(x, out, (const uint8_t *)gp(lb + LB_DATA) + 2, (int)dl - 2);
    else
        ok = 0;
    gfree(lb);
    return ok;
}
// a command's arguments in the game's format: plain ones as above, anything else an expression marked 0xFFFF
static void vanilla_args(P *x, Buf *a, const CmdQ *q, int operands) {
    int16_t cnt = 0;
    Buf v;
    v.n = 0;
    uint32_t params = rds32(q->entry + 0x14);
    while (cnt < q->np && !x->err && params) {
        skip_ws(x);
        const char *start = x->p;
        Tok one;
        int neg = 0;
        if (start + 1 < x->end && *start == '-' && (isdigit((unsigned char)start[1]) || start[1] == '.')) {
            x->p++;
            one = next(x);
            one.n = -one.n;
            neg = 1;
        } else {
            if (!operand_starts(x)) break;
            one = next(x);
        }
        const char *after = x->p;
        Tok nx = peek(x);
        if (one.k == K_NAME && nx.k == K_OP &&
            ops[nx.op].op == 40) {   // Quest.variable as a number: 'r' its reference, 's' / 'f' the variable
            uint32_t pt = rds32(params + 12u * (uint32_t)cnt + 4), f = form_by_name(one.s);
            VarQ lv, qv;
            if ((pt == 1 || pt == 2 || pt == 23) && f && !find_local(x, one.s, &lv)) {
                next(x);
                Tok m = next(x);
                uint32_t base = f;
                if (FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF) base = rds32(f + 0x20);
                uint32_t sf = base ? fme_component(base, "TESScriptableForm") : 0, script = sf ? rds32(sf + 4) : 0;
                if (m.k == K_NAME && script && find_script_var(x, script, m.s, &qv) && qv.type <= 1) {
                    put8(x, &v, 'r');
                    put16(x, &v, ref_index(x, f, one.s));
                    put8(x, &v, qv.type == 1 ? 's' : 'f');
                    put16(x, &v, qv.id);
                    cnt++;
                    Tok t = peek(x);
                    if (t.k == K_OP && ops[t.op].op == 99) next(x);
                    continue;
                }
                x->p = after;
            }
        }
        int plain = (one.k == K_NAME || one.k == K_NUM || one.k == K_STR) &&
                    !(nx.k == K_OP && (ops[nx.op].op == 24 || ops[nx.op].op == 40 || ops[nx.op].op == 35));
        if (plain && one.k == K_NAME) {
            CmdQ inner;
            VarQ lv;
            if (!find_local(x, one.s, &lv) && !form_by_name(one.s) && find_cmd(one.s, &inner)) plain = 0;
        }
        Buf lit;
        lit.n = 0;
        if (plain && vanilla_arg(x, params + 12u * (uint32_t)cnt, &one, start, after, &lit))
            put(x, &v, lit.b, lit.n);
        else {
            Buf e;
            e.n = 0;
            if (neg) {
                number(x, &e, -one.n, one.is_int);
                put8(x, &e, 20);
            } else {
                x->p = start;
                expression(x, &e, operands ? 25 : 3);
            }
            put16(x, &v, 0xFFFF);
            put16(x, &v, (uint16_t)(e.n + 2));
            put(x, &v, e.b, e.n);
        }
        cnt++;
        Tok t = peek(x);
        if (t.k == K_OP && ops[t.op].op == 99) next(x);
    }
    // an argument that isn't optional and wasn't given (as the game's own parser says it)
    if (!x->err && params && cnt < q->np && !rds32(params + 12u * (uint32_t)cnt + 8) && fme_source_compile)
        error(x, "Missing parameter %s.", (const char *)gp(rds32(params + 12u * (uint32_t)cnt)));
    put16(x, a, (uint16_t)cnt);
    put(x, a, v.b, v.n);
}
static void command(P *x, Buf *o, const CmdQ *q, uint16_t refidx, int dotted, int operands) {
    Buf a;
    a.n = 0;
    if (q->unknown) {   // a plugin's command the port doesn't have: how many arguments it takes isn't known
        const char *nm = (const char *)gp(rds32(q->entry));
        error(x, "the plugin command '%s' isn't supported yet", nm ? nm : "?");
        return;
    }
    const char *cn = (const char *)gp(rds32(q->entry));
    if (cn && !strcasecmp(cn, "Call")) {   // a format version, the function, its arguments
        put8(x, &a, 1);
        Buf f;
        f.n = 0;
        expression(x, &f, 25);
        put16(x, &a, (uint16_t)(f.n + 2));
        put(x, &a, f.b, f.n);
        args_expr(x, &a, 1, 20);
    } else if (q->kind == 3 && q->op == 0x1542)
        args_expr(x, &a, 0, 1);   // testexpr: one whole expression
    else if (q->kind == 1 && q->op == 0x153a)
        args_expr(x, &a, 0, 1);   // eval: one whole expression
    else if (q->kind == 1 && q->op == 0x1568)
        args_map(x, &a, 20);      // ar_Map: key::value pairs
    else if (q->kind == 1)
        args_expr(x, &a, 1, 20);   // NVSE's own: each argument an operand (ar_Size a == 3 is (ar_Size a) == 3)
    else
        vanilla_args(x, &a, q, operands);
    put8(x, o, dotted ? 'x' : 'X');
    put16(x, o, refidx);
    put16(x, o, q->op);
    put16(x, o, (uint16_t)(a.n + 2));
    put(x, o, a.b, a.n);
    x->cmd_tail = 1;
}
// a name: a variable, a command, a form; with what follows it (.var, .command)
static void name(P *x, Buf *o, const char *w, int operands) {
    (void)operands;
    VarQ v;
    CmdQ q;
    if (find_local(x, w, &v)) {
        put8(x, o, 'V');
        put8(x, o, (uint8_t)v.type);
        put16(x, o, 0);
        put16(x, o, v.id);
        return;
    }
    Tok t = peek(x);
    uint32_t f = form_by_name(w);
    if (f && t.k == K_OP && ops[t.op].op == 40) {   // form.var or form.command
        const char *save = x->p;
        next(x);
        Tok m = next(x);
        if (m.k == K_NAME) {
            uint32_t base = f;
            if (FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF) base = rds32(f + 0x20);
            uint32_t sf = base ? fme_component(base, "TESScriptableForm") : 0, script = sf ? rds32(sf + 4) : 0;
            if (FORM_TYPE(f) == FT_QUST) {
                uint32_t qs = fme_component(f, "TESScriptableForm");
                script = qs ? rds32(qs + 4) : 0;
            }
            if (script && find_script_var(x, script, m.s, &v)) {
                put8(x, o, 'V');
                put8(x, o, (uint8_t)v.type);
                put16(x, o, ref_index(x, f, w));
                put16(x, o, v.id);
                return;
            }
            if (find_cmd(m.s, &q)) {
                command(x, o, &q, ref_index(x, f, w), 0, 1);
                return;
            }
        }
        x->p = save;
    }
    if (find_cmd(w, &q)) {
        command(x, o, &q, 0, 0, 1);
        return;
    }
    if (f) {
        if (FORM_TYPE(f) == FT_GLOB) {
            put8(x, o, 'G');
            put16(x, o, ref_index(x, f, w));
        } else {
            put8(x, o, 'R');
            put16(x, o, ref_index(x, f, w));
        }
        return;
    }
    error(x, "unknown name '%s'", w);
}
// ---- lambdas: token F, its compiled size, then a whole small script (fme_compile_lambda) ----
uint32_t fme_compile_lambda(uint32_t parent_cd, const char *text, uint32_t *len);   // fme_script.c
static void lambda_out(P *x, Buf *o, const char *text) {
    uint32_t len = 0, data = fme_compile_lambda(x->sb, text, &len);
    if (!data) {
        error(x, "the function inside this expression didn't compile%s", "");
        return;
    }
    // A long function can overflow the game's 512-byte line buffer. Its
    // compiled data has script lifetime. Keep an index, never an address
    // supplied by script bytecode, in a source-only token.
    if (fme_source_compile && len > 96) {
        uint32_t fme_store_lambda(uint32_t, uint32_t);
        uint32_t index = fme_store_lambda(data, len);
        if (!index) { error(x, "too many compiled functions%s", ""); return; }
        put8(x, o, 'f');
        put32(x, o, index);
        return;
    }
    put8(x, o, 'F');
    put32(x, o, len);
    put(x, o, gp(data), (int)len);
}
// "{a, b} => expression" up to the parenthesis that closes it
static int arrow_lambda(P *x, Buf *o) {
    const char *save = x->p;
    skip_ws(x);
    if (x->p >= x->end || *x->p != '{') return 0;
    const char *b = x->p, *e = b;
    while (e < x->end && *e != '}')
        e++;
    const char *q = e < x->end ? e + 1 : e;
    while (q < x->end && (*q == ' ' || *q == '\t'))
        q++;
    if (q + 1 >= x->end || q[0] != '=' || q[1] != '>') {
        x->p = save;
        return 0;
    }
    q += 2;
    const char *body = q;
    int depth = 0, inq = 0;
    for (; q < x->end; q++) {
        if (*q == '"') inq = !inq;
        if (inq) continue;
        if (*q == '(')
            depth++;
        else if (*q == ')') {
            if (!depth) break;
            depth--;
        }
    }
    char text[1400];
    snprintf(text, sizeof text, "scn fmelambda\r\nbegin function %.*s\r\nSetFunctionValue %.*s\r\nend\r\n",
             (int)(e + 1 - b), b, (int)(q - body), body);
    lambda_out(x, o, text);
    x->p = q;
    return 1;
}
// "begin function {a, b}" ... "end" over several lines: the translator took the text out and left its number
// (\x04 then digits) in the parentheses
const char *fme_lambda_text(int n);   // fme_script.c
static int block_lambda(P *x, Buf *o) {
    const char *p = x->p;
    while (p < x->end && (*p == ' ' || *p == '\t'))
        p++;
    if (p >= x->end || *p != '\x04') return 0;
    int n = atoi(p + 1);
    p++;
    while (p < x->end && isdigit((unsigned char)*p))
        p++;
    x->p = p;
    const char *t = fme_lambda_text(n);
    if (!t) {
        error(x, "a function inside an expression is missing%s", "");
        return 1;
    }
    lambda_out(x, o, t);
    return 1;
}
static void primary(P *x, Buf *o, int operands) {
    {   // "(" then a lambda
        const char *save = x->p;
        Tok t0 = next(x);
        if (t0.k == K_OP && ops[t0.op].op == 22) {
            if (arrow_lambda(x, o) || block_lambda(x, o)) {
                Tok c = next(x);
                if (c.k != K_OP || ops[c.op].op != 23) error(x, "missing ) after a function%s", "");
                return;
            }
        }
        x->p = save;
    }
    Tok t = next(x);
    switch (t.k) {
    case K_NUM: number(x, o, t.n, t.is_int); return;
    case K_STR:
        put8(x, o, 'S');
        put16(x, o, (uint16_t)strlen(t.s));
        put(x, o, t.s, (int)strlen(t.s));
        return;
    case K_NAME: name(x, o, t.s, operands); return;
    case K_OP: {
        int op = ops[t.op].op;
        if (op == 22) {
            x->cmd_tail = 0;
            expression(x, o, 0);
            Tok c = next(x);
            if ((c.k != K_OP || ops[c.op].op != 23) && x->cmd_tail && c.k != K_END) {
                // text after a command's last argument, inside parentheses: passed over up to the ")" (as NVSE's
                // compiler does on Windows: $(GetMaxOf 1 2 3 4 5 6) is the largest of the first five)
                int depth = 0;
                while (c.k != K_END && !x->err) {
                    if (c.k == K_OP && ops[c.op].op == 22)
                        depth++;
                    else if (c.k == K_OP && ops[c.op].op == 23) {
                        if (!depth) break;
                        depth--;
                    }
                    c = next(x);
                }
            }
            x->cmd_tail = 0;
            if (c.k != K_OP || ops[c.op].op != 23) error(x, "missing )%s", "");
            return;
        }
        if (op == 15) {
            postfix(x, o, operands);
            put8(x, o, 20);
            return;
        }   // unary minus
        if (op == 16) {
            postfix(x, o, operands);
            put8(x, o, 34);
            return;
        }   // * dereference
        if (op == 11) {
            postfix(x, o, operands);
            put8(x, o, 37);
            return;
        }   // & box
        if (ops[t.op].unary) {
            postfix(x, o, operands);
            put8(x, o, (uint8_t)op);
            return;
        }
        break;
    }
    }
    error(x, "expected a value near '%.20s'", t.at ? t.at : "");
}
static void postfix(P *x, Buf *o, int operands) {   // primary, then [index] and .member
    primary(x, o, operands);
    for (;;) {
        Tok t = peek(x);
        if (t.k != K_OP || x->err) return;
        int op = ops[t.op].op;
        if (op == 24) {
            next(x);
            expression(x, o, 0);
            Tok c = next(x);
            if (c.k != K_OP || ops[c.op].op != 25) error(x, "missing ]%s", "");
            put8(x, o, 24);
            continue;
        }
        if (op == 35) {
            next(x);
            Tok m = next(x);
            if (m.k != K_NAME && m.k != K_STR) {
                error(x, "-> needs a key%s", "");
                return;
            }
            put8(x, o, 'S');
            put16(x, o, (uint16_t)strlen(m.s));
            put(x, o, m.s, (int)strlen(m.s));
            put8(x, o, 35);
            continue;
        }
        if (op == 40) {   // expression.command
            const char *save = x->p;
            next(x);
            Tok m = next(x);
            CmdQ q;
            if (m.k == K_NAME && find_cmd(m.s, &q)) {
                command(x, o, &q, 0, 1, 1);
                put8(x, o, 40);
                continue;
            }
            x->p = save;
            return;
        }
        return;
    }
}
static void expression(P *x, Buf *o, int minprec) {
    postfix(x, o, minprec >= 25);
    for (;;) {
        Tok t = peek(x);
        if (t.k != K_OP || x->err) return;
        int i = t.op, prec = ops[i].prec, op = ops[i].op;
        if (ops[i].unary || prec == 0 || prec == 90 || prec < minprec || op == 99) return;
        next(x);
        x->cmd_tail = 0;
        int right = prec == 2;   // assignments bind to the right
        expression(x, o, right ? prec : prec + 1);
        put8(x, o, (uint8_t)op);
    }
}
// arguments: a count byte, then each one's length and tokens
static void args_expr(P *x, Buf *o, int operands, int max) {
    Buf all;
    all.n = 0;
    int n = 0, after_comma = 0;
    while (n < max && !x->err && (operand_starts(x) ||
           (((!n && !operands) || after_comma) && peek(x).k == K_OP && ops[peek(x).op].op == 15))) {
        Buf e;
        e.n = 0;
        expression(x, &e, operands ? 25 : 0);
        put16(x, &all, (uint16_t)(e.n + 2));
        put(x, &all, e.b, e.n);
        n++;
        Tok t = peek(x);
        if (t.k == K_OP && ops[t.op].op == 99) {
            next(x);
            after_comma = 1;
        } else
            after_comma = 0;
    }
    put8(x, o, (uint8_t)n);
    put(x, o, all.b, all.n);
}
static void args_map(P *x, Buf *o, int max) {
    Buf all;
    all.n = 0;
    int n = 0, after_comma = 0;
    while (n < max && !x->err && (operand_starts(x) ||
           (after_comma && peek(x).k == K_OP && ops[peek(x).op].op == 15))) {
        Buf e;
        e.n = 0;
        expression(x, &e, 25);
        if (peek(x).k == K_OP && ops[peek(x).op].op == 36) {
            next(x);
            expression(x, &e, 25);
            put8(x, &e, 36);
        }
        put16(x, &all, (uint16_t)(e.n + 2));
        put(x, &all, e.b, e.n);
        n++;
        Tok t = peek(x);
        if (t.k == K_OP && ops[t.op].op == 99) {
            next(x);
            after_comma = 1;
        } else
            after_comma = 0;
    }
    put8(x, o, (uint8_t)n);
    put(x, o, all.b, all.n);
}

// ---- the parse function ----
// while / ForEach start with the offset of the line after their loop (filled in when the loop line compiles)
#define SB_OUT 0x20u   // the compiled data so far
#define SB_OUTOFF 0x24u
static struct {
    uint32_t sb, at;
} whiles[32];
static int nwhiles;
static int compile_line(uint32_t lb, uint32_t sb, uint16_t op, int expr_cmd) {
    char unwrapped[0x400];
    P x;
    memset(&x, 0, sizeof x);
    x.sb = sb;
    x.s = (const char *)gp(lb + LB_TEXT);
    uint32_t len = rds32(lb + LB_LEN), pos = rds32(lb + LB_POS), sl = (uint32_t)strnlen(x.s, 0x200);
    // at the start of a line the buffer says where the command's word ends; inside an if / set expression the game's
    // compiler hands over the rest of the line in a buffer of its own that says neither (the command's arguments are
    // then operands, and what follows them is the game's to read)
    int line_start = rds32(lb + 0x410) == op || (len == sl && pos > 0 && pos <= len);   // +0x410: the line's own opcode
    if (!line_start) {
        len = sl;
        pos = 0;
    }
    x.p = x.s + pos;
    x.end = x.s + len;
    // an expression the translator wrapped in a string (if eval "..."), so the game's own if/set compiler passes it on
    // whole: \x02 marks it, \x01 stands for its quotes
    const char *w = x.p;
    while (w < x.end && (*w == ' ' || *w == '\t'))
        w++;
    uint32_t used = 0;
    if (w + 1 < x.end && w[0] == '"' && w[1] == '\x02') {
        const char *q = w + 2;
        size_t n = 0;
        while (q < x.end && *q != '"' && n + 1 < sizeof unwrapped) {
            unwrapped[n++] = *q == '\x01' ? '"' : *q;
            q++;
        }
        unwrapped[n] = 0;
        if (q < x.end) q++;
        used = (uint32_t)(q - x.s);
        x.s = unwrapped;
        x.p = unwrapped;
        x.end = unwrapped + n;
    }
    Buf o;
    o.n = 0;
    const char *nm = (const char *)gp(rds32(CMD_TABLE + 40u * (uint32_t)(op - 0x1000)));
    if (!nm) nm = "";
    if (!strcasecmp(nm, "Call")) {   // Call: a format version, the function, then its arguments
        put8(&x, &o, 1);
        Buf f;
        f.n = 0;
        expression(&x, &f, 25);
        put16(&x, &o, (uint16_t)(f.n + 2));
        put(&x, &o, f.b, f.n);
        args_expr(&x, &o, 0, 20);
    } else if (!strcasecmp(nm, "while") || !strcasecmp(nm, "ForEach")) {
        put32(&x, &o, 0);
        args_expr(&x, &o, 0, 1);
        if (nwhiles < 32) {
            whiles[nwhiles].sb = sb;
            whiles[nwhiles++].at = rds32(sb + SB_OUTOFF) + 4;
        }
    } else if (!strcasecmp(nm, "ForEachAlt")) {   // the array, then one or two variables
        put32(&x, &o, 0);
        args_expr(&x, &o, 0, 3);
        if (nwhiles < 32) {
            whiles[nwhiles].sb = sb;
            whiles[nwhiles++].at = rds32(sb + SB_OUTOFF) + 4;
        }
    } else if (!strcasecmp(nm, "loop")) {
        if (!nwhiles || whiles[nwhiles - 1].sb != sb)
            error(&x, "loop without while, ForEach or ForEachAlt%s", "");
        else {
            nwhiles--;
            wrs32(rds32(sb + SB_OUT) + whiles[nwhiles].at, rds32(sb + SB_OUTOFF) + 4);
        }
    } else if (!strcasecmp(nm, "continue") || !strcasecmp(nm, "break")) {
        /* no data */
    } else if (!expr_cmd) {
        CmdQ q;
        memset(&q, 0, sizeof q);
        q.op = op;
        q.entry = CMD_TABLE + 40u * (uint32_t)(op - 0x1000);
        q.np = rds16(q.entry + 0x12);
        vanilla_args(&x, &o, &q, 1);
    } else {
        static const char *one[] = {"Let",    "eval",     "SetFunctionValue", "Print", "PrintDebug",
                                    "Assert", "TestExpr", "ToString",         "TypeOf"};
        int max = 20;
        for (size_t k = 0; k < sizeof one / sizeof one[0]; k++)
            if (!strcasecmp(nm, one[k])) max = 1;
        args_expr(&x, &o, !line_start && !used, max);
    }
    skip_ws(&x);
    if (!x.err && (line_start || used || x.moved) && x.p < x.end && *x.p != ';')
        error(&x, "unexpected text '%.30s'", x.p);
    if (x.err) {
        uint32_t f = gstrdup("%s"), m = gstrdup(x.msg), a[3] = {sb, f, m};
        fx->call(FNV_SCRIPT_ERROR, 3, a);
        gfree(f);
        gfree(m);
        return 0;
    }
    // inside an if / set expression the game's converter holds a command and its data in 64 bytes: a longer eval goes
    // to memory of its own, the line holding its address (0xFE, address, length; fme_expr.c c_eval); anything else
    // that long is refused
    if (!line_start && used && o.n > 48) {
        uint32_t g = gcalloc(1, (uint32_t)o.n), n0 = (uint32_t)o.n;
        memcpy(gp(g), o.b, (size_t)o.n);
        o.n = 0;
        put8(&x, &o, 0xFE);
        put32(&x, &o, g);
        put32(&x, &o, n0);
    } else if (!line_start && o.n > 56) {
        error(&x, "expression too long inside if or set: write it with eval or let%s", "");
        uint32_t f = gstrdup("%s"), m = gstrdup(x.msg), a[3] = {sb, f, m};
        fx->call(FNV_SCRIPT_ERROR, 3, a);
        gfree(f);
        gfree(m);
        return 0;
    }
    if (o.n > 0x1f0) {
        error(&x, "line too long once compiled%s", "");
        uint32_t f = gstrdup("%s"), m = gstrdup(x.msg), a[3] = {sb, f, m};
        fx->call(FNV_SCRIPT_ERROR, 3, a);
        gfree(f);
        gfree(m);
        return 0;
    }
    memcpy(gp(lb + LB_DATA), o.b, (size_t)o.n);
    wrs32(lb + LB_DLEN, (uint32_t)o.n);
    wrs32(lb + LB_POS, used ? used : x.moved ? len : (uint32_t)(x.p - x.s));
    if (getenv("FME_SHOW_COMPILE")) {
        char hex[2100];
        hex[0] = 0;
        int k = 0;
        for (int i = 0; i < o.n && k + 3 < (int)sizeof hex; i++)
            k += snprintf(hex + k, sizeof hex - (size_t)k, "%02x", o.b[i]);
        fx->log("compiled %s \"%.*s\": %s", nm, (int)(x.end - x.s), x.s, hex);
    }
    return 1;
}
int fme_compile_line_for_test(uint32_t lb, uint32_t sb, uint16_t op, int expr_cmd) { if (!fx) fx = fme_api(); return compile_line(lb, sb, op, expr_cmd); }
static void parse_tramp(CPU *c, uintptr_t ctx) {   // cdecl (parameter count, parameters, line buffer, script buffer)
    if (!fx) fx = fme_api();
    int expr_cmd = (ctx >> 16) & 1;
    if ((ctx >> 17) & 1) {   // a plugin's command the port doesn't have
        if (!fme_source_compile) {
            uint32_t a[4] = {ARG(0), ARG(1), ARG(2), ARG(3)};
            c->eax = fx->call(fme_default_parse(), 4, a);
            return;
        }
        const char *nm = (const char *)gp(rds32(CMD_TABLE + 40u * (uint32_t)((uint16_t)ctx - 0x1000)));
        char msg[160];
        snprintf(msg, sizeof msg, "the plugin command '%s' isn't supported yet", nm ? nm : "?");
        uint32_t f = gstrdup("%s"), m = gstrdup(msg), a[3] = {ARG(3), f, m};
        fx->call(FNV_SCRIPT_ERROR, 3, a);
        gfree(f);
        gfree(m);
        c->eax = 0;
        return;
    }
    if ((ctx >> 18) &
        1) {   // one of the game's own commands: the game's parser, unless a source script gives an argument in parentheses
        int mine = 0;
        if (fme_source_compile) {
            uint32_t lb = ARG(2), pos = rds32(lb + LB_POS), len = rds32(lb + LB_LEN);
            const char *t = (const char *)gp(lb + LB_TEXT);
            while (pos < len && (t[pos] == ' ' || t[pos] == '\t' || t[pos] == ','))
                pos++;
            // SwapTexture and other vanilla commands can take expressions
            // after literal arguments. Parentheses inside paths stay literal.
            int quoted = 0;
            for (; pos < len; pos++) {
                if (t[pos] == '"') quoted = !quoted;
                if (!quoted && t[pos] == ';') break;
                if (!quoted && t[pos] == '(') { mine = 1; break; }
            }
        }
        if (!mine) {
            uint32_t a[4] = {ARG(0), ARG(1), ARG(2), ARG(3)};
            c->eax = fx->call(fme_default_parse(), 4, a);
            return;
        }
        c->eax = (uint32_t)compile_line(ARG(2), ARG(3), (uint16_t)ctx, 0);
        return;
    }
    if (!expr_cmd &&
        !fme_source_compile) {   // a command with the game's parameters, outside a source script: the game's parser
        uint32_t a[4] = {ARG(0), ARG(1), ARG(2), ARG(3)};
        c->eax = fx->call(fme_default_parse(), 4, a);
        return;
    }
    c->eax = (uint32_t)compile_line(ARG(2), ARG(3), (uint16_t)ctx, expr_cmd);
}
uint32_t fme_expr_parser(uint16_t op) {
    return rt_host_fn_ctx(parse_tramp, (uintptr_t)op | 0x10000, "NVSE expression parser");
}
// the game's own commands: NVSE lets a source script write any argument as an expression in parentheses ("DamageAV (12) (...)")
uint32_t fme_vanilla_parser(uint16_t op) {
    return rt_host_fn_ctx(parse_tramp, (uintptr_t)op | 0x40000, "game command, expression arguments");
}
uint32_t fme_args_parser(uint16_t op) {
    return rt_host_fn_ctx(parse_tramp, op, "NVSE argument parser");
}

// the Function block's parameters: "{a, b}" -> format version 1, their count, each one's variable id and type
static void block_tramp(CPU *c, uintptr_t ctx) {
    (void)ctx;
    if (!fx) fx = fme_api();
    uint32_t lb = ARG(2), sb = ARG(3);
    P x;
    memset(&x, 0, sizeof x);
    x.sb = sb;
    x.s = (const char *)gp(lb + LB_TEXT);
    x.p = x.s;
    x.end = x.s + strnlen(x.s, 0x200);   // the begin line's rest
    Buf o;
    o.n = 0;
    put8(&x, &o, 1);
    put8(&x, &o, 0);
    Tok t = next(&x);
    int n = 0;
    if (t.k == K_OP && ops[t.op].op == 38) {
        for (;;) {
            t = next(&x);
            if (t.k == K_OP && ops[t.op].op == 39) break;
            if (t.k == K_OP && ops[t.op].op == 99) continue;
            VarQ v;
            if (t.k != K_NAME || !find_local(&x, t.s, &v)) {
                error(&x, "Function block: '%s' isn't a variable declared before it", t.s);
                break;
            }
            put16(&x, &o, v.id);
            put8(&x, &o, (uint8_t)v.type);
            n++;
        }
    } else if (t.k != K_END)
        error(&x, "Function block: its parameters go in { }%s", "");
    o.b[1] = (uint8_t)n;
    put8(&x, &o, 0);   // a closing zero, as NVSE's compiler writes
    if (x.err) {
        uint32_t f = gstrdup("%s"), m = gstrdup(x.msg), a[3] = {sb, f, m};
        fx->call(FNV_SCRIPT_ERROR, 3, a);
        gfree(f);
        gfree(m);
        c->eax = 0;
        return;
    }
    memcpy(gp(lb + LB_DATA), o.b, (size_t)o.n);
    wrs32(lb + LB_DLEN, (uint32_t)o.n);
    wrs32(lb + LB_POS, (uint32_t)(x.p - x.s));
    c->eax = 1;
}
uint32_t fme_block_parser(void) {
    return rt_host_fn_ctx(block_tramp, 0, "Function block parser");
}

// TESForm::GetFormByEditorID (0x483a00, hooks.txt): the game keeps few editor IDs at run time, so while a source
// script compiles, a name it doesn't find is looked up in the loaded plugins' records
int fme_edid_hook(CPU *c) {
    if (!fme_source_compile || in_edid_lookup) return 0;
    uint32_t np = rds32(c->esp + 4);
    if (np < 0x10000) return 0;
    if (!fx) fx = fme_api();
    uint32_t id = fme_edid_find((const char *)gp(np)), f = id ? fx->lookup_form(id) : 0;
    if (!f) return 0;
    c->eax = f;
    return 1;
}
uint32_t fme_unknown_parser(uint16_t op) {
    return rt_host_fn_ctx(parse_tramp, (uintptr_t)op | 0x20000, "unsupported plugin command");
}
