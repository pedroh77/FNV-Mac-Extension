// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible string variables and the commands that make, change and show text.
// A string variable is a number in a script variable: its ID here. Commands that return text return a new ID.
// Format strings (MessageEx, PrintToConsole, sv_Construct...): %g %f %.Nf %e %d %x numbers, %z a string variable,
// %n a form's name, %i a form ID, %k a key name, %a an ASCII character, %q a double quote, %r a new line, %% a percent.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#ifdef MACBETH_HOST
#include <sys/resource.h>
#endif
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
uint32_t fme_component(uint32_t form, const char *cls);
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_REFR = 58, FT_LAST_REF = 64 };
static int is_ref(uint32_t f) {
    return f && FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF;
}
static double num(const FMEArg *a) {
    return a->type == FME_PARAM_FLOAT ? a->f : (double)(int32_t)a->u;
}
static int given(const FMEArg *a) {
    return a->type != FME_PARAM_ABSENT;
}
#define A(n)                                                                                                           \
    FMEArg a[n];                                                                                                       \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    {                                                                                                                  \
        int k_ = nvse_param_count(c->opcode);                                                                          \
        if (k_ > n) k_ = n;                                                                                            \
        if (k_ && !fx->extract_args(c, a, k_)) return 1;                                                               \
        for (int i_ = k_; i_ < n; i_++)                                                                                \
            a[i_].type = FME_PARAM_ABSENT;                                                                             \
    }

// ---- the store: ID -> text (IDs from 1; a freed ID is reused) ----
typedef struct {
    char *s;
    uint8_t mod;
} Str;
static Str *strs;
static uint32_t nstrs, capstrs;
uint32_t fme_str_new(const char *s, uint8_t mod) {
    uint32_t i = 0;
    while (i < nstrs && strs[i].s)
        i++;
    if (i == nstrs) {
        if (nstrs == capstrs) {
            capstrs = capstrs ? capstrs * 2 : 256;
            strs = realloc(strs, sizeof *strs * capstrs);
        }
        nstrs++;
    }
    strs[i].s = strdup(s ? s : "");
    strs[i].mod = mod;
    return i + 1;
}
const char *fme_str_get(uint32_t id) {
    return id && id <= nstrs && strs[id - 1].s ? strs[id - 1].s : NULL;
}
void fme_str_set(uint32_t id, const char *s) {
    if (id && id <= nstrs && strs[id - 1].s) {
        free(strs[id - 1].s);
        strs[id - 1].s = strdup(s ? s : "");
    }
}
void fme_str_free(uint32_t id) {
    if (id && id <= nstrs && strs[id - 1].s) {
        free(strs[id - 1].s);
        strs[id - 1].s = NULL;
    }
}
uint32_t fme_str_count(void) {
    return nstrs;
}
int fme_str_mod(uint32_t id) {
    return id && id <= nstrs ? strs[id - 1].mod : 0xff;
}
void fme_str_clear_all(void) {
    for (uint32_t i = 0; i < nstrs; i++) {
        free(strs[i].s);
        strs[i].s = NULL;
    }
}
void fme_str_put(uint32_t id, const char *s, uint8_t mod) {   // a string under a given id (the co-save's)
    if (!id || id > 4000000) return;
    while (nstrs < id) {
        if (nstrs == capstrs) {
            capstrs = capstrs ? capstrs * 2 : 256;
            strs = realloc(strs, sizeof *strs * capstrs);
        }
        strs[nstrs].s = NULL;
        strs[nstrs++].mod = 0;
    }
    free(strs[id - 1].s);
    strs[id - 1].s = strdup(s ? s : "");
    strs[id - 1].mod = mod;
}
static uint8_t mod_of(const FMECall *c) {
    return c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff;
}
static int ret_str(const FMECall *c, double *r, const char *s) {
    *r = fme_str_new(s, mod_of(c));
    if (fx->is_console()) fx->console_print(">> \"%s\"", s ? s : "");
    return 1;
}

// GetCurrentEventName: the event whose handler is running, "" outside one (the events are in fme_expr.c)
static int c_currentevent(const FMECall *c, double *r) {
    const char *fme_current_event(void);
    return ret_str(c, r, fme_current_event());
}

// ---- names, keys ----
const char *fme_form_name(uint32_t f) {   // TESFullName: BSString {char *, length, capacity} at +4
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t fn = f ? fme_component(f, "TESFullName") : 0;
    const char *s = fn ? gp(rds32(fn + 4)) : NULL;
    return s ? s : "";
}
static const char *
dik_name(int k) {   // the names xNVSE's GetKeyName gives on Windows (the reference run); 256 up the mouse
    static const char *n[266] = {
        [1] = "Esc",        [2] = "1",          [3] = "2",           [4] = "3",          [5] = "4",
        [6] = "5",          [7] = "6",          [8] = "7",           [9] = "8",          [10] = "9",
        [11] = "0",         [12] = "-",         [13] = "=",          [14] = "Backspace", [15] = "Tab",
        [16] = "Q",         [17] = "W",         [18] = "E",          [19] = "R",         [20] = "T",
        [21] = "Y",         [22] = "U",         [23] = "I",          [24] = "O",         [25] = "P",
        [26] = "[",         [27] = "]",         [28] = "Enter",      [29] = "L-Ctrl",    [30] = "A",
        [31] = "S",         [32] = "D",         [33] = "F",          [34] = "G",         [35] = "H",
        [36] = "J",         [37] = "K",         [38] = "L",          [39] = ";",         [40] = "'",
        [41] = "~",         [42] = "L-Shift",   [43] = "\\",         [44] = "Z",         [45] = "X",
        [46] = "C",         [47] = "V",         [48] = "B",          [49] = "N",         [50] = "M",
        [51] = ",",         [52] = ".",         [53] = "/",          [54] = "R-Shift",   [55] = "Pad *",
        [56] = "L-Alt",     [57] = "Space",     [58] = "Caps Lock",  [59] = "F1",        [60] = "F2",
        [61] = "F3",        [62] = "F4",        [63] = "F5",         [64] = "F6",        [65] = "F7",
        [66] = "F8",        [67] = "F9",        [68] = "F10",        [69] = "Num",       [70] = "Scroll",
        [71] = "Pad 7",     [72] = "Pad 8",     [73] = "Pad 9",      [74] = "Pad -",     [75] = "Pad 4",
        [76] = "Pad 5",     [77] = "Pad 6",     [78] = "Pad +",      [79] = "Pad 1",     [80] = "Pad 2",
        [81] = "Pad 3",     [82] = "Pad 0",     [83] = "Pad .",      [86] = "<",         [87] = "F11",
        [88] = "F12",       [100] = "F13",      [101] = "F14",       [102] = "F15",      [115] = "/",
        [126] = "Pad .",    [141] = "Pad =",    [144] = "Prev",      [145] = "@",        [146] = ":",
        [147] = "_",        [149] = "Stop",     [151] = "Unlabeled", [153] = "Next",     [156] = "Pad Enter",
        [157] = "R-Ctrl",   [160] = "Mute",     [161] = "Calc",      [162] = "Play",     [164] = "Stop",
        [174] = "Vol -",    [176] = "Vol +",    [178] = "Web",       [179] = "Pad ,",    [181] = "Pad /",
        [183] = "PrntScrn", [184] = "R-Alt",    [197] = "Pause",     [199] = "Home",     [200] = "Up",
        [201] = "PgUp",     [203] = "Left",     [205] = "Right",     [207] = "End",      [208] = "Down",
        [209] = "PgDn",     [210] = "Insert",   [211] = "Delete",    [219] = "LWin",     [220] = "RWin",
        [255] = "Mouse1",   [256] = "Mouse1",   [257] = "Mouse2",    [258] = "Wheel",    [259] = "Button 3",
        [260] = "Button 4", [261] = "Button 5", [262] = "Button 6",  [263] = "Button 7", [264] = "WheelUp",
        [265] = "WheelDown"};
    return k >= 0 && k < 266 && n[k] ? n[k] : "<no key>";
}

// ---- the formatter; returns how many numeric arguments it used ----
int fme_format(char *out, size_t n, const char *fmt, const FMEArg *args, int nargs) {
    size_t o = 0;
    int k = 0;
#define PUT(s)                                                                                                         \
    do {                                                                                                               \
        const char *s_ = (s);                                                                                          \
        while (*s_ && o + 1 < n)                                                                                       \
            out[o++] = *s_++;                                                                                          \
    } while (0)
#define NEXT() (k < nargs ? num(&args[k++]) : 0.0)
#define NEXTU()                                                                                                        \
    (k < nargs ? (uint32_t)(args[k].type == FME_PARAM_FLOAT ? (uint32_t)(int64_t)args[k++].d : args[k++].u) : 0u)
    for (const char *f = fmt ? fmt : ""; *f && o + 1 < n;) {
        if (*f != '%') {
            out[o++] = *f++;
            continue;
        }
        f++;
        char spec[16] = "%";
        int s = 1;
        while (*f && strchr("0123456789.-+ #", *f) && s < 12)
            spec[s++] = *f++;
        char conv = *f ? *f++ : 0, b[600];
        switch (conv) {
        case '%': PUT("%"); break;
        case 'r':
        case 'R': PUT("\n"); break;
        case 'q': PUT("\""); break;
        case 'z':
        case 'Z': {
            const char *t = fme_str_get(NEXTU());
            PUT(t ? t : "");
            break;
        }
        case 'n':
        case 'N': {
            uint32_t f2 = fx->lookup_form(NEXTU());
            PUT(f2 ? fme_form_name(f2) : "<no name>");
            break;
        }
        case 'i':
        case 'I': {
            uint32_t id_ = NEXTU();
            snprintf(b, sizeof b, "%08X", id_ && fx->lookup_form(id_) ? id_ : 0);
            PUT(b);
            break;
        }   // an id that is no form (any more): 00000000, as on Windows
        case 'k':
        case 'K': PUT(dik_name((int)NEXT())); break;
        case 'a':
        case 'A': {
            b[0] = (char)(int)NEXT();
            b[1] = 0;
            PUT(b);
            break;
        }
        case 'x':
        case 'X':
            spec[s++] = conv;
            spec[s] = 0;
            snprintf(b, sizeof b, spec, (unsigned)(int64_t)NEXT());
            PUT(b);
            break;
        case 'd':
            spec[s++] = 'd';
            spec[s] = 0;
            snprintf(b, sizeof b, spec, (int)NEXT());
            PUT(b);
            break;
        case 'e':
        case 'E':
            break;   // NVSE's %e: nothing at all (how a script writes an empty string; MCM's titles); takes no argument
        case 'f':
        case 'F':
        case 'g':
        case 'G':
            spec[s++] = conv;
            spec[s] = 0;
            snprintf(b, sizeof b, spec, NEXT());
            PUT(b);
            break;
        default:
            if (conv) {
                b[0] = '%';
                b[1] = conv;
                b[2] = 0;
                PUT(b);
            }
            break;
        }
    }
    out[o] = 0;
    return k;
#undef PUT
#undef NEXT
#undef NEXTU
}
// a format-string command's arguments: the string and up to 20 values (more for the sv_ commands' extras)
#define FMT(n)                                                                                                         \
    FMEArg a[n];                                                                                                       \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    int na_ = nvse_param_count(c->opcode);                                                                             \
    if (na_ > n) na_ = n;                                                                                              \
    if (!fx->extract_args(c, a, na_)) return 1;                                                                        \
    int given_ = 0;                                                                                                    \
    while (given_ < na_ && given(&a[given_]))                                                                          \
        given_++;                                                                                                      \
    char text[2048];                                                                                                   \
    int used_ = fme_format(text, sizeof text, a[0].s, a + 1, given_ - 1);                                              \
    (void)used_

// ---- sv_ commands ----
static int c_sv_construct(const FMECall *c, double *r) {
    FMT(21);
    return ret_str(c, r, text);
}
static int c_sv_set(const FMECall *c, double *r) {
    FMT(22);
    uint32_t id = 1 + used_ < given_ ? (uint32_t)(int64_t)num(&a[1 + used_]) : 0;
    if (id) fme_str_set(id, text);
    return 1;
}
static int c_sv_compare(const FMECall *c, double *r) {
    FMT(23);
    int i = 1 + used_;
    const char *s = i < given_ ? fme_str_get((uint32_t)(int64_t)num(&a[i])) : NULL;
    int cs = i + 1 < given_ && num(&a[i + 1]) != 0;
    if (!s) {
        *r = -2;
        return 1;
    }
    int v = cs ? strcmp(text, s) : strcasecmp(text, s);
    *r = v < 0 ? -1 : v > 0 ? 1 : 0;
    return 1;   // the text against the variable (as on Windows)
}
static int c_sv_length(const FMECall *c, double *r) {
    A(1) const char *s = fme_str_get((uint32_t)(int64_t)num(&a[0]));
    *r = s ? (double)strlen(s) : -1;
    return 1;
}
static int c_sv_erase(const FMECall *c, double *r) {
    A(3) uint32_t id = (uint32_t)(int64_t)num(&a[0]);
    const char *s = fme_str_get(id);
    if (!s) return 1;
    size_t len = strlen(s), st = given(&a[1]) ? (size_t)num(&a[1]) : 0, cnt = given(&a[2]) ? (size_t)num(&a[2]) : len;
    if (st > len) return 1;
    if (cnt > len - st) cnt = len - st;
    char *t = strdup(s);
    memmove(t + st, t + st + cnt, len - st - cnt + 1);
    fme_str_set(id, t);
    free(t);
    return 1;
}
static int c_sv_substring(const FMECall *c, double *r) {
    A(3) const char *s = fme_str_get((uint32_t)(int64_t)num(&a[0]));
    if (!s) return 1;
    size_t len = strlen(s), st = given(&a[1]) ? (size_t)num(&a[1]) : 0, cnt = given(&a[2]) ? (size_t)num(&a[2]) : len;
    if (st > len) st = len;
    if (cnt > len - st) cnt = len - st;
    char *t = strndup(s + st, cnt);
    ret_str(c, r, t);
    free(t);
    return 1;
}
static int c_sv_tonumeric(const FMECall *c, double *r) {
    A(2) const char *s = fme_str_get((uint32_t)(int64_t)num(&a[0]));
    size_t st = given(&a[1]) ? (size_t)num(&a[1]) : 0;
    if (s && st <= strlen(s)) *r = strtod(s + st, NULL);
    return 1;
}
static int c_sv_insert(const FMECall *c, double *r) {
    FMT(23);
    int i = 1 + used_;
    uint32_t id = i < given_ ? (uint32_t)(int64_t)num(&a[i]) : 0;
    const char *s = fme_str_get(id);
    if (!s) return 1;
    size_t len = strlen(s), at = i + 1 < given_ ? (size_t)num(&a[i + 1]) : 0;
    if (at > len) at = len;
    size_t tl = strlen(text);
    char *t = malloc(len + tl + 1);
    memcpy(t, s, at);
    memcpy(t + at, text, tl);
    memcpy(t + at + tl, s + at, len - at + 1);
    fme_str_set(id, t);
    free(t);
    return 1;
}
static const char *find_in(const char *h, const char *needle, int cs) {
    return cs ? strstr(h, needle) : strcasestr(h, needle);
}
static int sv_search(const FMECall *c, double *r, int count) {
    FMT(25);
    int i = 1 + used_;
    const char *s = i < given_ ? fme_str_get((uint32_t)(int64_t)num(&a[i])) : NULL;
    *r = count ? 0 : -1;
    if (!s || !*text) return 1;
    size_t len = strlen(s), st = i + 1 < given_ ? (size_t)num(&a[i + 1]) : 0,
           cnt = i + 2 < given_ ? (size_t)num(&a[i + 2]) : len;
    int cs = i + 3 < given_ && num(&a[i + 3]) != 0;
    if (st > len) return 1;
    if (cnt > len - st) cnt = len - st;
    char *w = strndup(s + st, cnt);
    int n = 0;
    for (const char *p = w; (p = find_in(p, text, cs)); p += strlen(text)) {
        if (!count) {
            *r = (double)(st + (size_t)(p - w));
            break;
        }
        n++;
    }
    if (count) *r = n;
    free(w);
    return 1;
}
static int c_sv_count(const FMECall *c, double *r) {
    return sv_search(c, r, 1);
}
static int c_sv_find(const FMECall *c, double *r) {
    return sv_search(c, r, 0);
}
static int c_sv_replace(const FMECall *c, double *r) {   // "find|replace"
    FMT(26);
    int i = 1 + used_;
    uint32_t id = i < given_ ? (uint32_t)(int64_t)num(&a[i]) : 0;
    const char *s = fme_str_get(id);
    char *bar = strchr(text, '|');
    if (!s || !bar) return 1;
    *bar = 0;
    const char *what = text, *with = bar + 1;
    if (!*what) return 1;
    size_t len = strlen(s), st = i + 1 < given_ ? (size_t)num(&a[i + 1]) : 0,
           cnt = i + 2 < given_ ? (size_t)num(&a[i + 2]) : len;
    int cs = i + 3 < given_ && num(&a[i + 3]) != 0, how = i + 4 < given_ ? (int)num(&a[i + 4]) : 1 << 30;
    if (st > len) return 1;
    if (cnt > len - st) cnt = len - st;
    size_t cap = len * 2 + strlen(with) * 16 + 64;
    char *o = malloc(cap);
    size_t on = 0, p = 0;
    int done = 0;
    memcpy(o, s, st);
    on = st;
    p = st;
    while (p < st + cnt) {
        char *w = strndup(s + p, st + cnt - p);
        const char *hit = done < how ? find_in(w, what, cs) : NULL;
        if (!hit) {
            free(w);
            break;
        }
        size_t pre = (size_t)(hit - w), wl = strlen(with);
        if (on + pre + wl + 1 > cap) {
            cap = (on + pre + wl) * 2 + 64;
            o = realloc(o, cap);
        }
        memcpy(o + on, s + p, pre);
        on += pre;
        memcpy(o + on, with, wl);
        on += wl;
        p += pre + strlen(what);
        done++;
        free(w);
    }
    size_t rest = len - p;
    if (on + rest + 1 > cap) {
        cap = on + rest + 1;
        o = realloc(o, cap);
    }
    memcpy(o + on, s + p, rest + 1);
    fme_str_set(id, o);
    free(o);
    *r = done;
    return 1;
}
static int c_sv_getchar(const FMECall *c, double *r) {
    A(2) const char *s = fme_str_get((uint32_t)(int64_t)num(&a[0]));
    size_t i = (size_t)num(&a[1]);
    *r = s && i < strlen(s) ? (unsigned char)s[i] : -1;
    return 1;
}

// ---- characters ----
#define CHARP(fn, test)                                                                                                \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(1) int ch = (int)num(&a[0]);                                                                                 \
        *r = ch >= 0 && ch < 256 && (test);                                                                            \
        return 1;                                                                                                      \
    }
CHARP(c_isletter, isalpha(ch))
CHARP(c_isdigit, isdigit(ch))
CHARP(c_isprintable, isprint(ch)) CHARP(c_ispunct, ispunct(ch))
    CHARP(c_isupper, isupper(ch)) static int c_chartoascii(const FMECall *c, double *r) {
    A(1) *r = a[0].s[0] ? (unsigned char)a[0].s[0] : -1;
    return 1;
}
static int c_toupper(const FMECall *c, double *r) {
    A(1) *r = toupper((int)num(&a[0]));
    return 1;
}
static int c_tolower(const FMECall *c, double *r) {
    A(1) *r = tolower((int)num(&a[0]));
    return 1;
}
static int c_asciitochar(const FMECall *c, double *r) {
    A(1) char b[2] = {(char)(int)num(&a[0]), 0};
    return ret_str(c, r, b);
}
static int c_numtohex(const FMECall *c, double *r) {
    A(3) char b[64];
    int w = given(&a[1]) ? (int)num(&a[1]) : 8;
    if (w < 0 || w > 32) w = 8;
    snprintf(b, sizeof b, "%s%0*X", given(&a[2]) && num(&a[2]) != 0 ? "0x" : "", w, (unsigned)(int64_t)num(&a[0]));
    return ret_str(c, r, b);
}
static int c_inttobin(const FMECall *c, double *r) {
    A(3) char b[64];
    uint32_t v = (uint32_t)(int64_t)num(&a[0]);
    int w = given(&a[1]) ? (int)num(&a[1]) : 32;
    if (w < 1 || w > 32) w = 32;
    int o = 0;
    if (given(&a[2]) && num(&a[2]) != 0) {
        b[o++] = '0';
        b[o++] = 'b';
    }
    for (int i = w - 1; i >= 0; i--)
        b[o++] = (v >> i) & 1 ? '1' : '0';
    b[o] = 0;
    return ret_str(c, r, b);
}

// ---- forms as text ----
static uint32_t form_or_self(const FMECall *c, const FMEArg *a) {
    return a->u ? a->u : c->this_obj;
}
static int c_getname(const FMECall *c, double *r) {
    A(1) uint32_t f = form_or_self(c, &a[0]);
    return ret_str(c, r, f ? fme_form_name(f) : "");
}
static int c_getkeyname(const FMECall *c, double *r) {
    A(1) return ret_str(c, r, dik_name((int)num(&a[0])));
}
static int c_formidstring(const FMECall *c, double *r) {
    A(1) uint32_t f = form_or_self(c, &a[0]);
    char b[16];
    snprintf(b, sizeof b, "%08X", f ? FORM_ID(f) : 0);
    return ret_str(c, r, b);
}
static int c_modelpath(const FMECall *c, double *r) {   // TESModel: BSString path at +4
    A(1) uint32_t f = form_or_self(c, &a[0]);
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t m = f ? fme_component(f, "TESModel") : 0;
    const char *s = m ? gp(rds32(m + 4)) : NULL;
    return ret_str(c, r, s ? s : "");
}
// GetTexturePath form: the form's icon (TESTexture: BSString path at +4); a form with several textures, like armor, gives "".
// GetBipedIconPath which form: armor's inventory icon, 0 male, 1 female (TESBipedModelForm: TESIcon at +0x8c and +0x98).
static int c_texturepath(const FMECall *c, double *r) {
    A(1) uint32_t f = form_or_self(c, &a[0]);
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t t = f ? fme_component(f, "TESTexture") : 0;
    const char *s = t ? gp(rds32(t + 4)) : NULL;
    return ret_str(c, r, s ? s : "");
}
static int c_bipediconpath(const FMECall *c, double *r) {
    A(2) uint32_t f = form_or_self(c, &a[1]);
    if (is_ref(f)) f = rds32(f + 0x20);
    int which = (int)num(&a[0]);
    uint32_t b = f ? fme_component(f, "TESBipedModelForm") : 0;
    const char *s = b && (which == 0 || which == 1) ? gp(rds32(b + 0x8c + 0xc * (uint32_t)which + 4)) : NULL;
    return ret_str(c, r, s ? s : "");
}
// IsPluginInstalled / GetPluginVersion: the NVSE plugins whose commands run natively here, under the names they register
// on Windows (compared without case). Anything else: not installed, version -1.
static const struct {
    const char *name;
    double version;
} native_plugins[] = {
    {"JIP LN NVSE", 57.3},
    {"JIP NVSE Plugin", 57.3},
    {"JohnnyGuitarNVSE", 528},
    {"kNVSE", 46},
    {"ShowOffNVSE Plugin", 184},
    {"MCM Extensions", 1},
    {"ttw_nvse", 3.4},
    {"lStewieAl's Tweaks", 960},
};
// Native substitutes have no Windows release number. Report presence (0)
// only when the corresponding service is available. A versioned request
// must still fail unless we implement the versioned interface.
double fme_plugin_version(const char *name) {
    for (size_t i = 0; i < sizeof native_plugins / sizeof native_plugins[0]; i++)
        if (!strcasecmp(native_plugins[i].name, name)) return native_plugins[i].version;
#ifdef MACBETH_HOST
    extern int rt_fallout_tickfix_active(void);
    extern int host_fault_logger_active(void);
    if (!strcasecmp(name, "NVTF"))
        return rt_fallout_tickfix_active() ? 0 : -1;
    if (!strcasecmp(name, "CrashLogger"))
        return host_fault_logger_active() ? 0 : -1;
    if (!strcasecmp(name, "MLF")) {
        struct rlimit limit;
        return getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur >= 4096 ? 0 : -1;
    }
    if (!strcasecmp(name, "Improved Console")) return 0; // typed query results in exec_tramp
    if (!strcasecmp(name, "UI Organizer Plugin")) {
        extern int fme_ui_prefabs_active(void);
        return fme_ui_prefabs_active() ? 230 : -1; // public/private prefab interface
    }
    int fme_shader_loader_active(void), fme_local_map_size(void);
    if (!strcasecmp(name, "Fallout Shader Loader")) return fme_shader_loader_active() ? 140 : -1;
    if (!strcasecmp(name, "HighResLocalMaps")) return fme_local_map_size() ? 12 : -1;
    extern int fme_viewmodel_shading_fix, fme_high_res_water_fog, fme_high_res_screens;
    extern int fme_moonlight_nvse, fme_climate_control, fme_cloud_upgrade, fme_diamove;
    if (!strcasecmp(name, "ViewmodelShadingFix")) return fme_viewmodel_shading_fix ? 220 : -1;
    if (!strcasecmp(name, "HighResWaterFog")) return fme_high_res_water_fog ? 11 : -1;
    if (!strcasecmp(name, "MoonlightNVSE")) return fme_moonlight_nvse ? 210 : -1;
    if (!strcasecmp(name, "HDPipboy")) return fme_high_res_screens ? 1 : -1;
    if (!strcasecmp(name, "ClimateControl")) return fme_climate_control ? 1 : -1;
    if (!strcasecmp(name, "CloudUpgrade")) return fme_cloud_upgrade ? 1 : -1;
    if (!strcasecmp(name, "DiaMoveNVSE")) return fme_diamove ? 1 : -1;
#endif
    return -1;
}
static int c_isplugininstalled(const FMECall *c, double *r) {
    A(1) *r = fme_plugin_version(a[0].s) >= 0;
    return 1;
}
static int c_getpluginversion(const FMECall *c, double *r) {
    A(1) *r = fme_plugin_version(a[0].s);
    return 1;
}
static int c_nthmodname(const FMECall *c, double *r) {
    A(1) uint32_t d = rds32(0x011c3f2cu);
    int i = (int)num(&a[0]);
    uint32_t f = d && i >= 0 && i < (int)rds32(d + 0x218) ? rds32(d + 0x21c + 4u * (uint32_t)i) : 0;
    return ret_str(c, r, f ? (const char *)gp(f + 0x20) : "");
}
static int c_racename(const FMECall *c, double *r) {
    A(1) uint32_t f = form_or_self(c, &a[0]);
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t rf = f ? fme_component(f, "TESRaceForm") : 0;
    uint32_t race = rf ? rds32(rf + 4) : 0;
    return ret_str(c, r, race ? fme_form_name(race) : "");
}
static int c_classname(const FMECall *c, double *r) {
    A(1) uint32_t f = form_or_self(c, &a[0]);
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t cls = f && FORM_TYPE(f) == 42 ? rds32(f + 0x130) : 0;
    return ret_str(c, r, cls ? fme_form_name(cls) : "");
}
#define FNV_SET_FULLNAME 0x00489100u   // TESFullName::SetFullName(const char *) (thiscall)
static void set_name(uint32_t f, const char *s) {
    if (is_ref(f)) f = rds32(f + 0x20);
    uint32_t fn = f ? fme_component(f, "TESFullName") : 0;
    if (!fn) return;
    uint32_t g = gstrdup(s);
    fx->call_this(FNV_SET_FULLNAME, fn, 1, &g);
    gfree(g);
}
static int c_setname(const FMECall *c, double *r) {
    A(2) uint32_t f = a[1].u ? a[1].u : c->this_obj;
    if (f) set_name(f, a[0].s);
    return 1;
}
static int c_setnameex(const FMECall *c, double *r) {
    FMT(22);
    int i = 1 + used_;
    // the form follows the values the format used: in a value's place when a script gives fewer than 20 (then it came
    // through an expression: fme_form_args has it exactly, a float argument can't hold a form ID)
    extern uint32_t fme_form_args[32];
    uint32_t f = 0;
    if (i < given_) {
        if (i < 21 && fme_form_args[i])
            f = fx->lookup_form(fme_form_args[i]);
        else if (i >= 21)
            f = a[i].u;
    }
    memset(fme_form_args, 0, sizeof(uint32_t) * 32);
    if (!f) f = c->this_obj;
    if (f) set_name(f, text);
    return 1;
}
static int c_comparenames(const FMECall *c, double *r) {
    A(2) uint32_t f1 = a[0].u, f2 = a[1].u ? a[1].u : c->this_obj;
    if (!f1 || !f2) return 1;
    int v = strcasecmp(fme_form_name(f2), fme_form_name(f1));
    *r = v < 0 ? -1 : v > 0 ? 1 : 0;
    return 1;
}

// ---- actor values and faction ranks as text ----
// ActorValueInfo (the game's array at 0x011d61c8, 0x4d entries): TESFullName (localized), the default name (char *
// at +0x38) and the abbreviation (BSString at +0x3c)
#define FNV_AV_INFO 0x011d61c8u
static uint32_t av_info(int i) {
    return i >= 0 && i < 0x4d ? rds32(FNV_AV_INFO + 4u * (uint32_t)i) : 0;
}
static const char *av_text(int code,
                           int kind) {   // "Unknown" for a code past the list or a name that is empty (as on Windows)
    uint32_t v = code < 76 ? av_info(code) : 0;
    if (!v) return "Unknown";
    const char *t;
    if (kind == 1)
        t = fme_form_name(v);
    else {
        uint32_t p = rds32(v + (kind == 2 ? 0x3c : 0x38));
        t = p ? (const char *)gp(p) : "";
    }
    return t && *t ? t : "Unknown";
}
static int c_avstring(const FMECall *c, double *r) {
    A(1) return ret_str(c, r, av_text((int)a[0].u, 0));
}   // the script name
static int c_avstringc(const FMECall *c, double *r) {
    A(2) return ret_str(c, r, av_text((int)num(&a[0]), given(&a[1]) ? (int)num(&a[1]) : 0));
}
// TESFaction: the rank list (BSSimpleList {item, next}) at +0x3c; a rank: the male title (BSString) at +0, female at +8
static uint32_t faction_rank(uint32_t fac, int n) {
    if (!fac || FORM_TYPE(fac) != 8 || n < 0) return 0;
    for (uint32_t node = fac + 0x3c; node; node = rds32(node + 4), n--) {
        uint32_t item = rds32(node);
        if (!item) return 0;
        if (!n) return item;
    }
    return 0;
}
static int c_rankname(const FMECall *c, double *r) {
    A(3) uint32_t k = faction_rank(a[0].u, (int)num(&a[1]));
    int fem = given(&a[2]) && num(&a[2]) != 0;
    uint32_t p = k ? rds32(k + (fem ? 8 : 0)) : 0;
    return ret_str(c, r, p ? (const char *)gp(p) : "");
}
#define FNV_BSSTRING_SET 0x004037f0u                      // BSString::Set(const char *, length 0) (thiscall)
static int c_setrankname(const FMECall *c, double *r) {   // format string and values, faction, rank, female flag
    FMT(24);
    int i = 1 + used_;
    uint32_t fac = i < given_ ? a[i].u : 0;
    int n = i + 1 < given_ ? (int)num(&a[i + 1]) : 0;
    int fem = i + 2 < given_ && num(&a[i + 2]) != 0;
    uint32_t k = faction_rank(fac, n);
    if (!k) return 1;
    uint32_t g = gstrdup(text), z[2] = {g, 0};
    fx->call_this(FNV_BSSTRING_SET, k + (fem ? 8 : 0), 2, z);
    gfree(g);
    return 1;
}

// ---- settings as text ----
uint32_t fme_find_setting(const char *name, int ini);   // fme_nvse_game.c
static int c_gmst_string(const FMECall *c, double *r) {
    A(1) uint32_t s = fme_find_setting(a[0].s, 0);
    return ret_str(c, r, s ? (const char *)gp(rds32(s + 4)) : "");
}
static int c_ini_string(const FMECall *c, double *r) {
    A(1) uint32_t s = fme_find_setting(a[0].s, 1);
    return ret_str(c, r, s ? (const char *)gp(rds32(s + 4)) : "");
}
static int c_set_ini_string(const FMECall *c,
                            double *r) {   // the game keeps the char*: a copy from the game heap, never freed
    A(2) uint32_t s = fme_find_setting(a[0].s, 1);
    if (s) {
        wrs32(s + 4, gstrdup(a[1].s));
        *r = 1;
    }
    return 1;
}

// ---- messages ----
#define FNV_SHOW_MESSAGE                                                                                               \
    0x007052f0u   // Interface::ShowMessage(text, emotion, icon, sound, seconds, moveToHead) (cdecl)
#define FNV_QUEUE_MSGBOX 0x007a8e60u   // MessageMenu::AddMessageToQueue(...) (cdecl, 15 arguments)
static void corner_message(const char *text) {
    uint32_t g = gstrdup(text), empty = gstrdup("");
    float secs = 2.0f;
    uint32_t fs;
    memcpy(&fs, &secs, 4);
    uint32_t a[6] = {g, 0, empty, empty, fs, 0};
    fx->call(FNV_SHOW_MESSAGE, 6, a);
    gfree(g);
    gfree(empty);
}
// a corner message with its own icon (a texture path), sound (a Sound's editor id) and display time: JIP's MessageExAlt
void fme_corner_message_ex(const char *text, const char *icon, const char *sound, float secs) {
    uint32_t g = gstrdup(text), gi = gstrdup(icon ? icon : ""), gs = gstrdup(sound ? sound : "");
    uint32_t fs;
    memcpy(&fs, &secs, 4);
    uint32_t a[6] = {g, 0, gi, gs, fs, 0};
    fx->call(FNV_SHOW_MESSAGE, 6, a);
    gfree(g);
    gfree(gi);
    gfree(gs);
}
void fme_message_box(const char *text) {   // "message|button1|button2..." (one "Ok" button when none given)
    char *t = strdup(text), *parts[12];
    int n = 0;
    for (char *save = NULL, *p = strtok_r(t, "|", &save); p && n < 12; p = strtok_r(NULL, "|", &save))
        parts[n++] = p;
    if (!n) {
        free(t);
        return;
    }
    uint32_t msg = gstrdup(parts[0]), first = gstrdup(n > 1 ? parts[1] : "Ok"), empty = gstrdup("");
    uint32_t list = gcalloc(12, 4), va = gmalloc(4);
    for (int i = 2; i < n; i++)
        wrs32(list + 4u * (uint32_t)(i - 2), gstrdup(parts[i]));
    wrs32(va, list);
    float z = 0;
    uint32_t fz;
    memcpy(&fz, &z, 4);
    uint32_t a[15] = {msg, 0, empty, 0, 0, 0, 0x17, first, va, 1, 0, 0, fz, fz, fz};
    fx->call(FNV_QUEUE_MSGBOX, 15, a);
    free(t);   // the game copies the text; the guest strings are left (a few bytes per box)
}
static int c_messageex(const FMECall *c, double *r) {
    FMT(21);
    corner_message(text);
    return 1;
}
static int c_messageboxex(const FMECall *c, double *r) {
    FMT(21);
    if (getenv("FME_ECHO_LOG")) fx->log("MessageBoxEx: %s", text);
    fme_message_box(text);
    return 1;
}

// ---- model, icon and texture paths of forms (behaviour from xNVSE's source, Commands_String.cpp; written here) ----
// TESModel / TESIcon / TESTexture: the path is a BSString at +4. TESBipedModelForm: worn models at +0x0c (male) and
// +0x2c (female), ground models at +0x4c / +0x6c, icons at +0x8c / +0x98. "which" for the biped commands: odd = the
// female path; halved: 0 worn model, 1 ground model, 2 icon. A weapon's scope model is the TESModel at +0x1e8, only
// when the weapon has a scope (flag 4 of the byte at +0x100).
static void path_set(uint32_t bsstring, const char *text) {
    uint32_t g = gstrdup(text), z[2] = {g, 0};
    fx->call_this(FNV_BSSTRING_SET, bsstring, 2, z);
    gfree(g);
}
static uint32_t base_form_or_self(const FMECall *c, uint32_t f) {
    if (f && is_ref(f)) f = rds32(f + 0x20);
    if (!f && c->this_obj) f = rds32(c->this_obj + 0x20);
    return f;
}
static int c_iconpath(const FMECall *c, double *r) {
    A(1) uint32_t f = base_form_or_self(c, a[0].u), t = f ? fme_component(f, "TESIcon") : 0;
    const char *s = t ? gp(rds32(t + 4)) : NULL;
    return ret_str(c, r, s ? s : "");
}
static uint32_t biped_path(uint32_t form, uint32_t which, int icon) {   // the BSString, 0 when there is none
    uint32_t b = form ? fme_component(form, "TESBipedModelForm") : 0;
    if (!b) return 0;
    uint32_t fem = which % 2, kind = icon ? 2 : which / 2;
    return kind == 0   ? b + 0x0c + 0x20 * fem + 4
           : kind == 1 ? b + 0x4c + 0x20 * fem + 4
           : kind == 2 ? b + 0x8c + 0x0c * fem + 4
                       : 0;
}
static int biped_get(const FMECall *c, double *r, int icon) {
    A(2) uint32_t f = a[1].u ? a[1].u : c->this_obj ? rds32(c->this_obj + 0x20) : 0, p = biped_path(f, a[0].u, icon);
    const char *s = p ? gp(rds32(p)) : NULL;
    return ret_str(c, r, s ? s : "");
}
static int c_bipedmodelpath(const FMECall *c, double *r) {
    return biped_get(c, r, 0);
}
static int c_bipediconpath2(const FMECall *c, double *r) {
    return biped_get(c, r, 1);
}
// the ...EX setters: a format string and its values, then the command's own arguments
extern uint32_t fme_form_args[32];
static uint32_t trailing_form(const FMEArg *a, int i, int given) {
    uint32_t f = 0;
    if (i < given) {
        if (i < 21 && fme_form_args[i])
            f = fx->lookup_form(fme_form_args[i]);
        else if (i >= 21)
            f = a[i].u;
    }
    return f;
}
static int c_setmodelpathex(const FMECall *c, double *r) {
    FMT(22);
    uint32_t f = trailing_form(a, 1 + used_, given_);
    memset(fme_form_args, 0, sizeof(uint32_t) * 32);
    f = base_form_or_self(c, f);
    uint32_t m = f ? fme_component(f, "TESModel") : 0;
    if (m) path_set(m + 4, text);
    return 1;
}
static int c_seticonpathex(const FMECall *c, double *r) {
    FMT(22);
    uint32_t f = trailing_form(a, 1 + used_, given_);
    memset(fme_form_args, 0, sizeof(uint32_t) * 32);
    if (!f && c->this_obj) f = rds32(c->this_obj + 0x20);
    uint32_t t = f ? fme_component(f, "TESIcon") : 0;
    if (t) path_set(t + 4, text);
    return 1;
}
static int biped_set(const FMECall *c, double *r, int icon) {
    FMT(23);
    int i = 1 + used_;
    uint32_t which = i < given_ ? (i < 21 ? (uint32_t)num(&a[i]) : a[i].u) : 0, f = trailing_form(a, i + 1, given_);
    memset(fme_form_args, 0, sizeof(uint32_t) * 32);
    if (!f && c->this_obj) f = rds32(c->this_obj + 0x20);
    uint32_t p = biped_path(f, which, icon);
    if (p) path_set(p, text);
    return 1;
}
static int c_setbipedmodelpathex(const FMECall *c, double *r) {
    return biped_set(c, r, 0);
}
static int c_setbipediconpathex(const FMECall *c, double *r) {
    return biped_set(c, r, 1);
}
static uint32_t scope_model(const FMECall *c, uint32_t f) {
    if (!f && c->this_obj) f = rds32(c->this_obj + 0x20);
    return f && FORM_TYPE(f) == 40 && (rds8(f + 0x100) & 4) ? f + 0x1e8 : 0;
}
static int c_scopemodelpath(const FMECall *c, double *r) {
    A(1) uint32_t m = scope_model(c, a[0].u);
    const char *s = m ? gp(rds32(m + 4)) : NULL;
    return ret_str(c, r, s ? s : "");
}
int fme_remove_scope_path(const FMECall *c, double *r) {
    A(1) uint32_t m = scope_model(c, a[0].u);
    if (m) { path_set(m + 4, ""); *r = 1; }
    return 1;
}
static int c_setscopemodelpath(const FMECall *c, double *r) {
    A(2) uint32_t m = scope_model(c, a[1].u);
    if (m) path_set(m + 4, a[0].s);
    return 1;
}
// NumToHex_OLD number [width]: the number in upper-case hex, zero-filled to the width (8 at most, and by default)
static int c_numtohex_old(const FMECall *c, double *r) {
    A(2) uint32_t w = a[1].type == FME_PARAM_ABSENT ? 8 : a[1].u;
    if (w > 8) w = 8;
    char b[16];
    snprintf(b, sizeof b, "%0*X", (int)w, a[0].u);
    return ret_str(c, r, b);
}

// ---- an actor base's extra animation names (behaviour from xNVSE's source, Commands_Misc.cpp; written here) ----
// TESAnimation of an NPC or creature base: a list of names at +4. GetNthAnimation n [form], AddAnimation name [form],
// DelAnimation name [form] (the first with that name, without regard to case), DelAnimations [form]. As NVSE's code
// runs: when the form given is a reference it is the calling reference's base that is used, not the given one's; and
// DelAnimations does nothing for a creature.
static uint32_t anim_list(const FMECall *c, uint32_t f, int npc_only) {
    if (!f) f = c->this_obj;
    if (f && is_ref(f)) f = c->this_obj && is_ref(c->this_obj) ? rds32(c->this_obj + 0x20) : 0;
    if (!f || (FORM_TYPE(f) != 0x2a && FORM_TYPE(f) != 0x2b) || (npc_only && FORM_TYPE(f) != 0x2a)) return 0;
    uint32_t an = fme_component(f, "TESAnimation");
    return an ? an + 4 : 0;
}
static int c_nthanimation(const FMECall *c, double *r) {
    A(2) int want = (int32_t)a[0].u;
    uint32_t l = want >= 0 ? anim_list(c, a[1].u, 0) : 0;
    const char *nm = NULL;
    int i = -1;
    for (uint32_t m = l; m; m = rds32(m + 4)) {
        if (!rds32(m) && !rds32(m + 4) && m == l) break;
        if (++i == want) {
            nm = gp(rds32(m));
            break;
        }
    }
    return ret_str(c, r, nm ? nm : "");
}
static int c_addanimation(const FMECall *c, double *r) {
    A(2) if (!a[0].s[0]) return 1;
    uint32_t l = anim_list(c, a[1].u, 0);
    if (!l) return 1;
    uint32_t g = gstrdup(a[0].s), n = l;
    while (rds32(n + 4))
        n = rds32(n + 4);
    if (rds32(n)) {
        uint32_t nn = fx->alloc(8);
        if (!nn) return 1;
        wrs32(nn, g);
        wrs32(nn + 4, 0);
        wrs32(n + 4, nn);
    } else
        wrs32(n, g);
    return 1;
}
static int c_delanimation(const FMECall *c, double *r) {
    A(2) if (!a[0].s[0]) return 1;
    uint32_t l = anim_list(c, a[1].u, 0);
    if (!l) return 1;
    for (uint32_t prev = 0, m = l; m; prev = m, m = rds32(m + 4)) {
        const char *nm = gp(rds32(m));
        if (!nm || strcasecmp(nm, a[0].s)) continue;
        uint32_t nx = rds32(m + 4);
        if (!prev) {
            if (nx) {
                wrs32(m, rds32(nx));
                wrs32(m + 4, rds32(nx + 4));
            } else
                wrs32(m, 0);
        } else
            wrs32(prev + 4, nx);
        break;
    }
    return 1;
}
static int c_delanimations(const FMECall *c, double *r) {
    A(1) uint32_t l = anim_list(c, a[0].u, 1);
    if (l) {
        wrs32(l, 0);
        wrs32(l + 4, 0);
    }
    return 1;
}

// The two deprecated setters take one formatted string "name|value" (the first | divides it). As NVSE's code has
// them, their names are crossed: SetStringGameSettingEX_DEPRECATED sets an INI setting, and
// SetStringIniSetting_DEPRECATED sets a game setting, and that one only if it is a string setting (its name starts
// with s). 1 when set.
static int deprecated_set(const FMECall *c, double *r, int ini) {
    FMT(21);
    char *bar = strchr(text, '|');
    if (!bar) return 1;
    *bar = 0;
    uint32_t s = fme_find_setting(text, ini);
    if (!s) return 1;
    if (!ini) {
        const char *nm = gp(rds32(s + 8));
        if (!nm || (nm[0] | 0x20) != 's') return 1;
    }
    wrs32(s + 4, gstrdup(bar + 1));
    *r = 1;
    return 1;
}
static int c_set_gmst_ex_deprecated(const FMECall *c, double *r) {
    return deprecated_set(c, r, 1);
}
static int c_set_ini_deprecated(const FMECall *c, double *r) {
    return deprecated_set(c, r, 0);
}
// SetEditorID form name: always 1 once the arguments are read
void fme_edid_set(const char *s, uint32_t id);
static int c_seteditorid(const FMECall *c, double *r) {
    A(2) if (!a[0].u) return 1;
    fme_edid_set(a[1].s, FORM_ID(a[0].u));
    *r = 1;
    return 1;
}

// ---- the console and debug output, with the full formatter (replacing fme_nvse.c's simpler ones) ----
static int debug_mode;
int fme_debug_mode(void) {
    return debug_mode;
}
static int c_printtoconsole(const FMECall *c, double *r) {
    FMT(21);
    fx->console_print("%s", text);
    return 1;
}
static int c_debugprint(const FMECall *c, double *r) {
    if (!debug_mode) {
        *r = 0;
        return 1;
    }
    return c_printtoconsole(c, r);
}
static int c_setdebugmode(const FMECall *c, double *r) {
    A(1) debug_mode = num(&a[0]) != 0;
    return 1;
}
static int c_getdebugmode(const FMECall *c, double *r) {
    (void)c;
    *r = debug_mode;
    return 1;
}

FMEExecute nvse_strings_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"GetCurrentEventName", c_currentevent},
        {"sv_Construct", c_sv_construct},
        {"sv_Set", c_sv_set},
        {"sv_Compare", c_sv_compare},
        {"sv_Length", c_sv_length},
        {"sv_Erase", c_sv_erase},
        {"sv_SubString", c_sv_substring},
        {"sv_ToNumeric", c_sv_tonumeric},
        {"sv_Insert", c_sv_insert},
        {"sv_Count", c_sv_count},
        {"sv_Find", c_sv_find},
        {"sv_Replace", c_sv_replace},
        {"sv_GetChar", c_sv_getchar},
        {"IsLetter", c_isletter},
        {"IsDigit", c_isdigit},
        {"IsPrintable", c_isprintable},
        {"IsPunctuation", c_ispunct},
        {"IsUpperCase", c_isupper},
        {"CharToAscii", c_chartoascii},
        {"ToUpper", c_toupper},
        {"ToLower", c_tolower},
        {"AsciiToChar", c_asciitochar},
        {"NumToHex", c_numtohex},
        {"IntToBin", c_inttobin},
        {"GetName", c_getname},
        {"SetStringGameSettingEX_DEPRECATED", c_set_gmst_ex_deprecated},
        {"SetStringIniSetting_DEPRECATED", c_set_ini_deprecated},
        {"SetEditorID", c_seteditorid},
        {"GetNthAnimation", c_nthanimation},
        {"AddAnimation", c_addanimation},
        {"DelAnimation", c_delanimation},
        {"DelAnimations", c_delanimations},
        {"GetIconPath", c_iconpath},
        {"GetBipedModelPath", c_bipedmodelpath},
        {"GetBipedIconPath", c_bipediconpath2},
        {"SetModelPathEX", c_setmodelpathex},
        {"SetIconPathEX", c_seticonpathex},
        {"SetBipedModelPathEX", c_setbipedmodelpathex},
        {"SetBipedIconPathEX", c_setbipediconpathex},
        {"GetScopeModelPath", c_scopemodelpath},
        {"SetScopeModelPath", c_setscopemodelpath},
        {"NumToHex_OLD", c_numtohex_old},
        {"GetKeyName", c_getkeyname},
        {"GetFormIDString", c_formidstring},
        {"GetModelPath", c_modelpath},
        {"IsPluginInstalled", c_isplugininstalled},
        {"GetPluginVersion", c_getpluginversion},
        {"GetTexturePath", c_texturepath},
        {"GetBipedIconPath", c_bipediconpath},
        {"GetNthModName", c_nthmodname},
        {"GetRaceName", c_racename},
        {"GetNameOfClass", c_classname},
        {"SetName", c_setname},
        {"SetNameEx", c_setnameex},
        {"CompareNames", c_comparenames},
        {"GetStringGameSetting", c_gmst_string},
        {"GetStringIniSetting", c_ini_string},
        {"SetStringIniSetting", c_set_ini_string},
        {"ActorValueToString", c_avstring},
        {"ActorValueToStringC", c_avstringc},
        {"GetNthFactionRankName", c_rankname},
        {"SetNthFactionRankNameEX", c_setrankname},
        {"MessageEx", c_messageex},
        {"MessageBoxEx", c_messageboxex},
        {"PrintToConsole", c_printtoconsole},
        {"DebugPrint", c_debugprint},
        {"SetDebugMode", c_setdebugmode},
        {"GetDebugMode", c_getdebugmode},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
