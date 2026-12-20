// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// FME source scripts: mod scripts shipped as source text (SCTX, no compiled SCDA) are compiled by the game's own
// script compiler at startup, so mods can be written without the GECK. NVSE syntax is translated first:
//   int / array_var / string_var x        -> long x
//   let x := expr   (also +=, -=, *=, /=) -> set x to expr
//   if eval (expr) / elseif eval (expr)   -> if (expr) / elseif (expr)
//   print "text"                          -> PrintToConsole "text"
// and editor IDs the game no longer knows at run time (Caps001) become form IDs, from the loaded plugins' records.
// Expressions beyond the game's own (strings, arrays, user functions) need FME's expression engine (to come).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <zlib.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int fme_is_command(const char *name);   // fme.c
static const FMEInterface *fx;
uint32_t fme_watch_script;   // the last script compiled from source (testing: fme.c logs the runner entering it)

#define FNV_DATA_HANDLER 0x011c3f2cu
#define FNV_CONSOLE 0x0071b160u   // ConsoleManager::Instance(bool): +0 its ScriptCompiler
#define FNV_CD_CTOR 0x005ae490u   // the compile state (thiscall)
#define FNV_CD_DTOR 0x005ae5c0u
#define FNV_COMPILE 0x005aeb90u   // ScriptCompiler::Compile(script, compileState) (thiscall)
#define CD_SIZE 0x80u

// ---- scripts as they load (hooks.txt: Script::Load) ----
static uint32_t *loaded;
static int nloaded, caploaded;
void fme_on_script_load(CPU *c) {
    if (nloaded == caploaded) {
        caploaded = caploaded ? caploaded * 2 : 1024;
        loaded = realloc(loaded, sizeof *loaded * (size_t)caploaded);
    }
    loaded[nloaded++] = c->ecx;
}

// ---- editor IDs from the loaded plugins ----
typedef struct {
    char *edid;
    uint32_t id;
} Edid;
typedef struct {
    uint32_t id;
    char *text;
} Source;
static Source *sources;
static int nsources;
static Source *texts;
static int ntexts;   // sources of scripts that are compiled too
typedef struct {
    uint32_t quest, script;
} QuestScript;   // the plugins' quests and their scripts
static QuestScript *qscripts;
static int nqscripts;
static Edid *edids;
static int nedids, capedids;
static int edid_cmp(const void *a, const void *b) {
    return strcasecmp(((const Edid *)a)->edid, ((const Edid *)b)->edid);
}
static void edid_add(const char *s, uint32_t id) {
    if (nedids == capedids) {
        capedids = capedids ? capedids * 2 : 65536;
        edids = realloc(edids, sizeof *edids * (size_t)capedids);
    }
    edids[nedids].edid = strdup(s);
    edids[nedids++].id = id;
}
static uint32_t edid_find(const char *s) {
    Edid k = {(char *)s, 0};
    Edid *e = bsearch(&k, edids, (size_t)nedids, sizeof *edids, edid_cmp);
    return e ? e->id : 0;
}
static void build_edids(void);
uint32_t fme_edid_find(const char *s) {
    build_edids();
    return edid_find(s);
}
// a form id's editor ID from the plugins' records ("" when none), for text that names forms (PrintVar)
const char *fme_edid_of(uint32_t id) {
    build_edids();
    for (int i = 0; i < nedids; i++)
        if (edids[i].id == id) return edids[i].edid;
    return "";
}
// SetEditorID (NVSE): the name becomes known to scripts compiled from now on (an existing name moves to the new form)
void fme_edid_set(const char *s, uint32_t id) {
    build_edids();
    if (!s || !*s) return;
    Edid k = {(char *)s, 0};
    Edid *e = bsearch(&k, edids, (size_t)nedids, sizeof *edids, edid_cmp);
    if (e) {
        e->id = id;
        return;
    }
    edid_add(s, id);
    qsort(edids, (size_t)nedids, sizeof *edids, edid_cmp);
}
static int mod_index_of(const char *name) {
    uint32_t d = rds32(FNV_DATA_HANDLER);
    if (!d) return -1;
    for (uint32_t i = 0; i < rds32(d + 0x218) && i < 255; i++) {
        uint32_t f = rds32(d + 0x21c + 4 * i);
        if (f && !strcasecmp((const char *)gp(f + 0x20), name)) return (int)i;
    }
    return -1;
}
// one plugin: every record's EDID, its form ID mapped to the load order through the plugin's masters
static void scan_plugin(const char *path, int self) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *d = malloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(d);
        return;
    }
    fclose(f);
    int masters[256], nm = 0;
    uint32_t hsize = *(uint32_t *)(d + 4);
    for (uint32_t j = 24; j + 6 <= 24 + hsize;) {   // TES4: MAST subrecords
        uint16_t sl = *(uint16_t *)(d + j + 4);
        if (!memcmp(d + j, "MAST", 4) && nm < 255) masters[nm++] = mod_index_of((const char *)d + j + 6);
        j += 6 + sl;
    }
    unsigned char buf[512];
    for (long i = 24 + hsize; i + 24 <= n;) {
        if (!memcmp(d + i, "GRUP", 4)) {
            i += 24;
            continue;
        }   // walk into every group
        uint32_t size = *(uint32_t *)(d + i + 4), flags = *(uint32_t *)(d + i + 8), id = *(uint32_t *)(d + i + 12);
        const unsigned char *rec = d + i + 24;
        size_t rl = size;
        if (flags & 0x40000 && size > 4) {   // compressed: the first few hundred bytes are enough for the EDID
            z_stream z = {0};
            inflateInit(&z);
            z.next_in = (Bytef *)rec + 4;
            z.avail_in = size - 4;
            z.next_out = buf;
            z.avail_out = sizeof buf;
            inflate(&z, Z_SYNC_FLUSH);
            rl = sizeof buf - z.avail_out;
            inflateEnd(&z);
            rec = buf;
        }
        if (!memcmp(d + i, "SCPT", 4) && !(flags & 0x40000)) {   // a script: source only (no SCDA)?
            const unsigned char *sctx = NULL;
            uint16_t sl = 0;
            int has_data = 0;
            for (uint32_t j = 0; j + 6 <= size;) {
                uint16_t l = *(uint16_t *)(d + i + 24 + j + 4);
                if (!memcmp(d + i + 24 + j, "SCDA", 4) && l) has_data = 1;
                if (!memcmp(d + i + 24 + j, "SCTX", 4)) {
                    sctx = d + i + 24 + j + 6;
                    sl = l;
                }
                j += 6 + l;
            }
            int m = (int)(id >> 24), g = m < nm ? masters[m] : self;
            if (sctx && has_data && g >= 0) {   // compiled too: the source kept for @compare
                texts = realloc(texts, sizeof *texts * (size_t)(ntexts + 1));
                texts[ntexts].id = ((uint32_t)g << 24) | (id & 0xffffff);
                texts[ntexts++].text = strndup((const char *)sctx, sl);
            }
            if (sctx && !has_data && g >= 0) {
                sources = realloc(sources, sizeof *sources * (size_t)(nsources + 1));
                sources[nsources].id = ((uint32_t)g << 24) | (id & 0xffffff);
                sources[nsources++].text = strndup((const char *)sctx, sl);
            }
        }
        if (!memcmp(d + i, "QUST", 4) && !(flags & 0x40000)) {   // which script a quest runs
            for (uint32_t j = 0; j + 6 <= size;) {
                uint16_t l = *(uint16_t *)(d + i + 24 + j + 4);
                if (!memcmp(d + i + 24 + j, "SCRI", 4) && l == 4) {
                    uint32_t sid = *(uint32_t *)(d + i + 24 + j + 6);
                    int sm = (int)(sid >> 24), qm = (int)(id >> 24);
                    int sg = sm < nm ? masters[sm] : self, qg = qm < nm ? masters[qm] : self;
                    if (sg >= 0 && qg >= 0) {
                        qscripts = realloc(qscripts, sizeof *qscripts * (size_t)(nqscripts + 1));
                        qscripts[nqscripts].quest = ((uint32_t)qg << 24) | (id & 0xffffff);
                        qscripts[nqscripts++].script = ((uint32_t)sg << 24) | (sid & 0xffffff);
                    }
                }
                j += 6 + l;
            }
        }
        if (rl >= 6 && !memcmp(rec, "EDID", 4)) {
            uint16_t sl = *(uint16_t *)(rec + 4);
            if (sl > 1 && 6u + sl <= rl) {
                char name[300];
                snprintf(name, sizeof name, "%.*s", (int)sl, (const char *)rec + 6);
                int m = (int)(id >> 24), g = m < nm ? masters[m] : self;
                if (g >= 0) edid_add(name, ((uint32_t)g << 24) | (id & 0xffffff));
            }
        }
        i += 24 + size;
    }
    free(d);
}
static void build_edids(void) {
    if (nedids) return;
    if (!fx) fx = fme_api();
    uint32_t d = rds32(FNV_DATA_HANDLER);
    if (!d) return;
    for (uint32_t i = 0; i < rds32(d + 0x218) && i < 255; i++) {
        uint32_t f = rds32(d + 0x21c + 4 * i);
        if (!f) continue;
        char p[1400];
        snprintf(p, sizeof p, "%s/Data/%s", rt_game_dir, (const char *)gp(f + 0x20));
        scan_plugin(p, (int)i);
    }
    edid_add("BobbyPin", 0x0au);   // FalloutNV.exe built-in EDID for Lockpick (0x0A), used by MCMExtender
    edid_add("UMON", 0x14fu);      // FalloutNV.exe built-in MGEF "Usage Monitor Effect" (0x14F), used by PipBoyUITweaks
    qsort(edids, (size_t)nedids, sizeof *edids, edid_cmp);
    fx->log("source scripts: %d editor IDs from %u plugins", nedids, rds32(d + 0x218));
}

// ---- the translation ----
static int word_is(const char *p, const char *w) {
    size_t n = strlen(w);
    return !strncasecmp(p, w, n) && !(isalnum((unsigned char)p[n]) || p[n] == '_');
}
static void append(char **o, size_t *n, size_t *cap, const char *s, size_t len) {
    if (*n + len + 1 > *cap) {
        *cap = (*n + len + 1) * 2;
        *o = realloc(*o, *cap);
    }
    memcpy(*o + *n, s, len);
    *n += len;
    (*o)[*n] = 0;
}
#define APP(s) append(&out, &on, &cap, (s), strlen(s))
#define APPN(s, l) append(&out, &on, &cap, (s), (l))
// names declared as variables in the script (never replaced by form IDs)
static char vars[1024][64];
static int nvars;
static int is_var(const char *w) {
    for (int i = 0; i < nvars; i++)
        if (!strcasecmp(vars[i], w)) return 1;
    return 0;
}
// an expression: editor IDs -> form IDs (outside string literals; not variables, commands or keywords)
static void expr(char **o, size_t *on_, size_t *cap_, const char *s, const char *end, int *missing) {
    char *out = *o;
    size_t on = *on_, cap = *cap_;
    for (const char *p = s; p < end;) {
        if (*p == '"') {
            const char *q = p + 1;
            while (q < end && *q != '"')
                q++;
            if (q < end) q++;
            APPN(p, (size_t)(q - p));
            p = q;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_') {
            const char *q = p;
            while (q < end && (isalnum((unsigned char)*q) || *q == '_'))
                q++;
            char w[128];
            snprintf(w, sizeof w, "%.*s", (int)(q - p), p);
            uint32_t id = 0;
            int after_dot = p > s && p[-1] == '.';
            if (!after_dot && !is_var(w) && !fme_is_command(w) && strcasecmp(w, "player") &&
                strcasecmp(w, "playerref") && !(q < end && *q == '.' && 0))
                id = edid_find(w);

            id = 0;   // names stay: the game's compiler finds them through fme_edid_hook
            if (!strcasecmp(w, "playerref")) {
                APP("player");
                p = q;
                continue;
            }   // the name its reference parser knows
            if (id) {
                char h[16];
                snprintf(h, sizeof h, "%08X", id);
                APP(h);
            } else {
                if (!id && !after_dot && !is_var(w) && !fme_is_command(w) && missing) (*missing)++;
                APPN(p, (size_t)(q - p));
            }
            p = q;
            continue;
        }
        APPN(p, 1);
        p++;
    }
    *o = out;
    *on_ = on;
    *cap_ = cap;
}
void fme_compile_types_reset(void);
void fme_compile_type(const char *name, int type);   // fme_compile.c
int fme_nvse_kind_of(const char *name);              // fme_nvse.c
// a line that assigns to a variable without a command: the assignment's operator, else NULL
static const char *assignment(const char *p, const char *end) {
    const char *q = p;
    if (!(isalpha((unsigned char)*q) || *q == '_')) return NULL;
    char w[64];
    size_t n = 0;
    while (q < end && (isalnum((unsigned char)*q) || *q == '_') && n < 63)
        w[n++] = *q++;
    w[n] = 0;
    if (fme_is_command(w) || !strcasecmp(w, "set") || !strcasecmp(w, "if") || !strcasecmp(w, "elseif") ||
        !strcasecmp(w, "return") || !strcasecmp(w, "end"))
        return NULL;
    int depth = 0, inq = 0;
    for (; q < end; q++) {
        if (*q == '"') inq = !inq;
        if (inq) continue;
        if (*q == '[' || *q == '(')
            depth++;
        else if (*q == ']' || *q == ')')
            depth--;
        else if (!depth && *q == '=') {
            if (q + 1 < end && (q[1] == '=' || q[1] == '>')) return NULL;
            if (q > p && strchr("!<>", q[-1])) return NULL;
            return q > p && strchr(":+-*/^|&%", q[-1]) ? q - 1 : q;
        } else if (!depth && (*q == ' ' || *q == '\t')) {
            const char *r = q;
            while (r < end && (*r == ' ' || *r == '\t'))
                r++;
            if (r < end && !strchr("=:+-*/^|&%[.", *r)) return NULL;
        }
    }
    return NULL;
}
// form.variable with the form named by its editor ID (a quest's or a reference's variable): the game's own compiler
// doesn't find those variables at run time (it says "Unknown variable"), so such lines go to NVSE's parser
static int form_var(const char *p, const char *end) {
    int inq = 0;
    for (const char *q = p; q < end; q++) {
        if (*q == '"') {
            inq = !inq;
            continue;
        }
        if (inq) continue;
        if ((isalpha((unsigned char)*q) || *q == '_') &&
            (q == p || !(isalnum((unsigned char)q[-1]) || q[-1] == '_' || q[-1] == '.'))) {
            const char *e = q;
            while (e < end && (isalnum((unsigned char)*e) || *e == '_'))
                e++;
            if (e + 1 < end && *e == '.' && (isalpha((unsigned char)e[1]) || e[1] == '_')) {
                char w[128];
                snprintf(w, sizeof w, "%.*s", (int)(e - q), q);
                if (!is_var(w) && strcasecmp(w, "player") && strcasecmp(w, "playerref") && edid_find(w)) {
                    const char *v = e + 1;
                    char m[128];
                    size_t n = 0;
                    while (v < end && n < 127 && (isalnum((unsigned char)*v) || *v == '_'))
                        m[n++] = *v++;
                    m[n] = 0;
                    if (!fme_is_command(m)) return 1;
                }
            }
            q = e - 1;
        }
    }
    return 0;
}
int fme_command_opcode(const char *name);   // fme.c
static int first_is_ext(const char *p,
                        const char *end) {   // a line whose command is an extender's (its arguments: fme_compile.c)
    char w[64];
    size_t n = 0;
    while (p + n < end && n < 63 && (isalnum((unsigned char)p[n]) || p[n] == '_')) {
        w[n] = p[n];
        n++;
    }
    w[n] = 0;
    return n && !is_var(w) && fme_command_opcode(w) >= 0x1400;
}
static int first_is_nvse(const char *p, const char *end) {   // a line whose command NVSE's expression parser compiles
    char w[64];
    size_t n = 0;
    while (p + n < end && n < 63 && (isalnum((unsigned char)p[n]) || p[n] == '_')) {
        w[n] = p[n];
        n++;
    }
    w[n] = 0;
    return n && fme_nvse_kind_of(w) == 1;
}
// lambda parameters declared in place ("{int x, ref r} => ...", "begin function {int x}" inside an expression) become
// declarations after the script's first line, the braces keeping the names
static int hoisted_seen(char (*seen)[64], int *nseen, const char *name, size_t len) {
    if (len == 0 || len >= 64) return 0;
    for (int i = 0; i < *nseen; i++)
        if (strlen(seen[i]) == len && !strncasecmp(seen[i], name, len)) return 1;
    if (*nseen < 128) {
        memcpy(seen[*nseen], name, len);
        seen[*nseen][len] = 0;
        (*nseen)++;
    }
    return 0;
}
static int src_declares_var(const char *src, const char *name, size_t len) {
    static const char *types[] = {"short", "long", "int", "float", "ref", "reference", "array_var", "string_var"};
    for (const char *p = src; *p;) {
        const char *nl = strchr(p, '\n'), *end = nl ? nl : p + strlen(p);
        const char *q = p;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r')) q++;
        if (q < end && *q != ';') {
            for (unsigned i = 0; i < 8; i++) {
                if (!word_is(q, types[i])) continue;
                const char *v = q + strlen(types[i]);
                while (v < end && (*v == ' ' || *v == '\t')) v++;
                const char *ve = v;
                while (ve < end && (isalnum((unsigned char)*ve) || *ve == '_')) ve++;
                if ((size_t)(ve - v) == len && !strncasecmp(v, name, len)) return 1;
                break;
            }
        }
        p = nl ? nl + 1 : end;
    }
    return 0;
}
static char *hoist_params(const char *src) {
    static const char *types[] = {"short", "long", "int", "float", "ref", "reference", "array_var", "string_var"};
    size_t n = strlen(src), cap = n * 2 + 256, o = 0, dn = 0;
    char *body = malloc(cap), *decl = malloc(cap);
    char seen[128][64];
    int nseen = 0;
    int any = 0, inq = 0;
    for (const char *p = src; *p;) {
        if (*p == '"') inq = !inq;
        if (*p == '\n') inq = 0;
        // Typed output variables inside an argument, e.g. GetCameraMovement (float x) (float y).
        if (*p == '(' && !inq) {
            const char *q = p + 1;
            for (unsigned i = 0; i < 8; ++i) {
                if (!word_is(q, types[i])) continue;
                const char *v = q + strlen(types[i]);
                while (*v == ' ' || *v == '\t') v++;
                const char *end = v;
                while (isalnum((unsigned char)*end) || *end == '_') end++;
                const char *eq = end;
                while (*eq == ' ' || *eq == '\t') eq++;
                int assign = *eq == '=' && eq[1] != '=';
                if (end == v || (!assign && *end != ')')) break;
                if (assign) body[o++] = '(';
                if (!hoisted_seen(seen, &nseen, v, (size_t)(end - v)) && !src_declares_var(src, v, (size_t)(end - v)))
                    dn += (size_t)sprintf(decl + dn, "%.*s\r\n", (int)(end-q), q);
                o += (size_t)sprintf(body + o, "%.*s", (int)(end-v), v);
                any = 1;
                p = assign ? end : end + 1;
                break;
            }
            if (p != q - 1) continue;
        }
        if (*p == '{' && !inq) {
            const char *e = p + 1;
            while (*e && *e != '}' && *e != '\n')
                e++;
            int typed = 0;
            for (size_t t = 0; t < 8; t++) {
                const char *q = p + 1;
                while (*q == ' ' || *q == '\t')
                    q++;
                if (word_is(q, types[t])) typed = 1;
            }
            if (*e == '}' && typed) {
                body[o++] = '{';
                const char *q = p + 1;
                int first = 1;
                while (q < e) {
                    while (q < e && (*q == ' ' || *q == '\t' || *q == ','))
                        q++;
                    const char *w = q;
                    while (q < e && (isalnum((unsigned char)*q) || *q == '_'))
                        q++;
                    const char *nm = q;
                    while (nm < e && (*nm == ' ' || *nm == '\t'))
                        nm++;
                    const char *ne = nm;
                    while (ne < e && (isalnum((unsigned char)*ne) || *ne == '_'))
                        ne++;
                    if (ne > nm && q > w) {
                        if (!hoisted_seen(seen, &nseen, nm, (size_t)(ne - nm)) && !src_declares_var(src, nm, (size_t)(ne - nm)))
                            dn += (size_t)sprintf(decl + dn, "%.*s %.*s\r\n", (int)(q - w), w, (int)(ne - nm), nm);
                        o += (size_t)sprintf(body + o, "%s%.*s", first ? "" : ", ", (int)(ne - nm), nm);
                        first = 0;
                        any = 1;
                    }
                    q = ne > q ? ne : q + 1;
                }
                body[o++] = '}';
                p = e + 1;
                continue;
            }
        }
        body[o++] = *p++;
    }
    body[o] = 0;
    decl[dn] = 0;
    if (!any) {
        free(decl);
        return body;
    }
    const char *b = body;
    while (*b == '\r' || *b == '\n' || *b == ' ' || *b == '\t')
        b++;
    const char *nl = strchr(b, '\n');
    char *out = malloc(o + dn + 8);
    size_t h = nl ? (size_t)(nl - body) + 1 : o;
    memcpy(out, body, h);
    memcpy(out + h, decl, dn);
    strcpy(out + h + dn, body + h);
    free(body);
    free(decl);
    return out;
}
// functions written over several lines inside an expression, "(begin function {a}" ... "end)": the game's compiler
// works a line at a time, so each one's text is kept here and its place in the line becomes "(\x04number)"
static char **lambda_texts;
static int nlambda_texts;
const char *fme_lambda_text(int n) {
    return n >= 0 && n < nlambda_texts ? lambda_texts[n] : NULL;
}
static const char *find_begin(const char *p, const char *end) {   // "(" then "begin", outside quotes, on one line
    int inq = 0;
    for (; p < end && *p != '\n'; p++) {
        if (*p == '"') inq = !inq;
        if (!inq && *p == '(') {
            const char *q = p + 1;
            while (*q == ' ' || *q == '\t')
                q++;
            if (word_is(q, "begin")) return p;
        }
    }
    return NULL;
}
static char *extract_lambdas(const char *src) {
    size_t n = strlen(src), o = 0;
    char *out = malloc(n + 64);
    for (const char *l = src; *l;) {
        const char *e = strchr(l, '\n');
        const char *le = e ? e : l + strlen(l);
        const char *nx = e ? e + 1 : le;
        const char *b = find_begin(l, le);
        if (!b) {
            memcpy(out + o, l, (size_t)(nx - l));
            o += (size_t)(nx - l);
            l = nx;
            continue;
        }
        // the header is the rest of this line; the body runs to the end line at the same depth
        const char *hdr = b + 1;
        size_t cap = 256 + strlen(hdr), tn;
        char *text = malloc(cap + 64);
        tn = (size_t)sprintf(text, "scn fmelambda\r\n%.*s\r\n", (int)(le - hdr - (le > hdr && le[-1] == '\r')), hdr);
        const char *m = nx, *tail = NULL;
        int depth = 0;
        while (*m) {
            const char *me = strchr(m, '\n');
            const char *mle = me ? me : m + strlen(m);
            const char *mnx = me ? me + 1 : mle;
            const char *w = m;
            while (w < mle && (*w == ' ' || *w == '\t'))
                w++;
            if (word_is(w, "end") && !depth) {
                tail = w + 3;
                nx = mnx;
                tn += (size_t)sprintf(text + tn, "end\r\n");
                m = mle;
                break;
            }
            if (word_is(w, "end"))
                depth--;
            else if (find_begin(m, mle))
                depth++;
            memcpy(text + tn, m, (size_t)(mnx - m));
            tn += (size_t)(mnx - m);
            text[tn] = 0;
            m = mnx;
        }
        if (!tail) {
            free(text);
            memcpy(out + o, l, (size_t)(nx - l));
            o += (size_t)(nx - l);
            l = nx;
            continue;
        }
        lambda_texts = realloc(lambda_texts, sizeof *lambda_texts * (size_t)(nlambda_texts + 1));
        lambda_texts[nlambda_texts] = text;
        memcpy(out + o, l, (size_t)(b - l));
        o += (size_t)(b - l);
        o += (size_t)sprintf(out + o, "(\x04%d", nlambda_texts++);
        // the rest of the end line (its ")" and whatever follows) carries on this line; it may hold another function
        size_t tl = (size_t)(m - tail);
        char *rest = malloc(tl + 3 + strlen(nx) + 1);
        memcpy(rest, tail, tl);
        strcpy(rest + tl, "\r\n");
        strcpy(rest + tl + 2, nx);
        char *more = extract_lambdas(rest);
        free(rest);
        out = realloc(out, o + strlen(more) + 8);
        strcpy(out + o, more);
        o += strlen(more);
        free(more);
        out[o] = 0;
        return out;
    }
    out[o] = 0;
    return out;
}
static char *translate2(const char *src);
char *fme_translate(const char *src) {
    // Preserve line numbers while removing NVSE block comments. Quoted
    // paths and semicolon comments may contain literal comment delimiters.
    char *clean = strdup(src);
    int quoted = 0, block = 0, comment = 0;
    for (char *p = clean; *p; p++) {
        if (*p == '\r' || *p == '\n') { quoted = comment = 0; continue; }
        if (block) {
            if (*p == '*' && p[1] == '/') { block = 0; *p++ = ' '; }
            *p = ' ';
        } else if (!comment) {
            if (*p == '"') quoted = !quoted;
            if (!quoted && *p == ';') comment = 1;
            if (!quoted && *p == '/' && p[1] == '*') { block = 1; *p++ = ' '; *p = ' '; }
        }
    }
    char *h = hoist_params(clean);
    free(clean);
    char *t = translate2(h);
    free(h);
    char *x = extract_lambdas(t);
    free(t);
    return x;
}
static char *translate2(const char *src) {
    char *out = NULL;
    size_t on = 0, cap = 0;
    nvars = 0;
    fme_compile_types_reset();
    // first pass: variable names
    for (const char *l = src; *l;) {
        const char *e = strpbrk(l, "\r\n");
        if (!e) e = l + strlen(l);
        const char *p = l;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        if (word_is(p, "let")) { p += 3; while (p < e && isspace((unsigned char)*p)) p++; }
        if (word_is(p, "foreach")) {
            p += 7;
            while (p < e && (*p == ' ' || *p == '\t')) p++;
        }
        const char *types[] = {"short", "long", "int", "float", "ref", "reference", "array_var", "string_var"};
        for (size_t t = 0; t < 8; t++)
            if (word_is(p, types[t])) {
                const char *v = p + strlen(types[t]);
                while (v < e && (*v == ' ' || *v == '\t'))
                    v++;
                const char *ve = v;
                while (ve < e && (isalnum((unsigned char)*ve) || *ve == '_'))
                    ve++;
                if (ve > v && nvars < 1024) {
                    snprintf(vars[nvars++], 64, "%.*s", (int)(ve - v), v);
                    static const int nv[] = {
                        1, 1, 1, 0, 4, 4, 3, 2};   // NVSE's variable types: float 0, int 1, string 2, array 3, ref 4
                    fme_compile_type(vars[nvars - 1], nv[t]);
                }
            }
        l = *e == '\r' && e[1] == '\n' ? e + 2 : *e ? e + 1 : e;
    }
    for (const char *l = src; *l;) {
        const char *e = strpbrk(l, "\r\n");
        if (!e) e = l + strlen(l);
        const char *p = l;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        APPN(l, (size_t)(p - l));   // keep the indentation
        const char *semi = p;
        {
            int q = 0;
            while (semi < e && (q || *semi != ';')) {
                if (*semi == '"') q = !q;
                semi++;
            }
        }   // comments
        const char *end = semi;
        while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
            end--;
        int missing = 0;
        // NVSE accepts inline declarations. The game needs a declaration
        // and a separate assignment, or a declared iterator for ForEach.
        int loop_decl = word_is(p, "foreach");
        const char *type = p;
        if (word_is(p, "let")) {
            type += 3;
            while (type < end && isspace((unsigned char)*type)) type++;
        }
        if (loop_decl) {
            type += 7;
            while (type < end && isspace((unsigned char)*type)) type++;
        }
        int as_long = word_is(type, "int") || word_is(type, "array_var") || word_is(type, "string_var");
        if (as_long || word_is(type, "ref") || word_is(type, "float") || word_is(type, "long") ||
            word_is(type, "short") || word_is(type, "reference")) {
            const char *v = type;
            while (v < end && !isspace((unsigned char)*v)) v++;
            if (as_long) APP("long");
            else APPN(type, (size_t)(v - type));
            while (v < end && isspace((unsigned char)*v)) v++;
            const char *ve = v;
            while (ve < end && (isalnum((unsigned char)*ve) || *ve == '_')) ve++;
            const char *eq = ve;
            while (eq < end && isspace((unsigned char)*eq)) eq++;
            APP(" ");
            if (loop_decl || (eq < end && (*eq == '=' || (*eq == ':' && eq[1] == '=')))) {
                APPN(v, (size_t)(ve - v));
                if (loop_decl) {
                    APP("\r\nforeach ");
                    APPN(v, (size_t)(end - v));
                } else {
                    APP("\r\nlet ");
                    APPN(v, (size_t)(ve - v));
                    APP(" :=");
                    eq += *eq == ':' ? 2 : 1;
                    APPN(eq, (size_t)(end - eq));
                }
            } else APPN(v, (size_t)(end - v));
        } else if (word_is(p, "let") || word_is(p, "print") || first_is_nvse(p, end) ||
                   first_is_ext(p, end)) {   // NVSE's own parser (fme_compile.c)
            APPN(p, (size_t)(end - p));
        } else if (0 && word_is(p, "set") && form_var(p, end)) {   // set a to Q.b: as let a := Q.b
            const char *a = p + 3;
            int inq = 0;
            const char *to = NULL;
            for (const char *q = a; q + 3 < end; q++) {
                if (*q == '"') inq = !inq;
                if (!inq && (q[0] == ' ' || q[0] == '\t') && !strncasecmp(q + 1, "to", 2) &&
                    (q[3] == ' ' || q[3] == '\t')) {
                    to = q;
                    break;
                }
            }
            if (to) {
                APP("let");
                APPN(a, (size_t)(to - a));
                APP(" :=");
                APPN(to + 3, (size_t)(end - to - 3));
            } else
                APPN(p, (size_t)(end - p));
        } else if (assignment(p, end)) {   // x = expr, x += 1, a[0] := ...: NVSE compiles these as Let
            const char *eq = assignment(p, end);
            APP("let ");
            APPN(p, (size_t)(eq - p));
            if (*eq == '=') {
                APP(":=");
                APPN(eq + 1, (size_t)(end - eq - 1));
            } else
                APPN(eq, (size_t)(end - eq));
        } else if (0) {
            const char *a = p + 3, *op = NULL;
            int q = 0;
            for (const char *s = a; s + 1 < end; s++) {
                if (*s == '"') q = !q;
                if (!q && s[1] == '=' && strchr(":+-*/", *s)) {
                    op = s;
                    break;
                }
            }
            if (op) {
                const char *lhs = a;
                while (*lhs == ' ' || *lhs == '\t')
                    lhs++;
                const char *lhe = op;
                while (lhe > lhs && (lhe[-1] == ' ' || lhe[-1] == '\t'))
                    lhe--;
                APP("set ");
                APPN(lhs, (size_t)(lhe - lhs));
                APP(" to ");
                if (*op != ':') {
                    APPN(lhs, (size_t)(lhe - lhs));
                    char ops[4] = {' ', *op, ' ', 0};
                    APP(ops);
                    APP("(");
                }
                expr(&out, &on, &cap, op + 2, end, &missing);
                if (*op != ':') APP(")");
            } else
                APPN(p, (size_t)(end - p));
        } else if (word_is(p, "if") || word_is(p, "elseif")) {
            const char *k = p + (word_is(p, "if") ? 2 : 6);
            APPN(p, (size_t)(k - p));
            const char *x = k;
            while (x < end && (*x == ' ' || *x == '\t'))
                x++;
            int fv =
                0;   // Quest.variable: the game's own compiler takes it, now that it finds the quest (fme_edid_hook)
            // NVSE parenthesized command argument (e.g. "Player.GetAV (fItemStat) < iComp"): route through eval.
            for (const char *q = x, *prev = NULL; q < end && !fv; q++) {
                if (*q == '"') { while (++q < end && *q != '"') {} continue; }
                if (*q == '(' && prev && (isalnum((unsigned char)*prev) || *prev == '_')) fv = 1;
                if (*q != ' ' && *q != '\t') prev = q;
            }
            if (word_is(x, "eval") || end - x > 56 || fv) {   // NVSE's expression: to eval's parser whole, as a string (fme_compile.c unwraps it)
                if (word_is(x, "eval")) x += 4;
                while (x < end && (*x == ' ' || *x == '\t'))
                    x++;
                APP(" eval \"\x02");
                for (const char *q = x; q < end; q++) {
                    char ch = *q == '"' ? '\x01' : *q;
                    APPN(&ch, 1);
                }
                APP("\"");
            } else {
                APP(" ");
                expr(&out, &on, &cap, x, end, &missing);
            }
        } else if (word_is(p, "print")) {
            const char *x = p + 5;
            while (x < end && (*x == ' ' || *x == '\t'))
                x++;
            APP("PrintToConsole ");
            if (*x == '"') {
                APP("\"");
                for (const char *s = x + 1; s < end && *s != '"'; s++) {
                    if (*s == '%')
                        APP("%%");
                    else
                        APPN(s, 1);
                }
                APP("\"");
            } else
                APPN(x, (size_t)(end - x));
        } else if (word_is(p, "scn") || word_is(p, "scriptname") || word_is(p, "begin") || word_is(p, "end") ||
                   word_is(p, "short") || word_is(p, "long") || word_is(p, "float") || word_is(p, "ref") ||
                   word_is(p, "reference")) {
            APPN(p, (size_t)(end - p));
        } else
            expr(&out, &on, &cap, p, end, &missing);
        APP("\r\n");
        l = *e == '\r' && e[1] == '\n' ? e + 2 : *e ? e + 1 : e;
    }
    return out ? out : strdup("");
}

// ---- compiling ----
static int compile(uint32_t script, const char *text) {
    uint32_t one = 1, con = fx->call(FNV_CONSOLE, 1, &one), compiler = con ? rds32(con) : 0;
    if (!compiler) return 0;
    extern int fme_source_compile;
    fme_source_compile++;
    uint32_t cd = gcalloc(1, CD_SIZE), t = gstrdup(text);
    fx->call_this(FNV_CD_CTOR, cd, 0, NULL);
    wrs32(cd + 0x00, t);   // the source
    wrs32(cd + 0x08, 0);   // the compiler (0: scripts in plugins)
    wrs8(cd + 0x18, 1);    // set: the compiler copies the result (data, variables, references) into the script
                           // itself, as for console lines (a whole script's compile leaves that to the editor)
    wrs32(cd + 0x4c, script);
    uint32_t a[2] = {script, cd};
    int ok = (int)(fx->call_this(FNV_COMPILE, compiler, 2, a) & 0xff);
    fme_source_compile--;
    fx->call_this(FNV_CD_DTOR, cd, 0, NULL);
    gfree(cd);
    gfree(t);
    return ok && rds32(script + 0x20) != 0;
}
// a script from source text (the autorun's @script): a new Script form, not saved; 0 if it doesn't compile
#define FNV_SCRIPT_CTOR_ 0x005aa0f0u
#define FNV_FORM_NOSAVE_ 0x00484490u
void fme_compile_error_clear(void);
const char *fme_compile_error_text(void);
uint32_t fme_script_from_source(const char *src) {
    fme_compile_error_clear();
    fx = fme_api();
    build_edids();
    uint32_t s = gcalloc(1, 0x54);
    fx->call_this(FNV_SCRIPT_CTOR_, s, 0, NULL);
    fx->call_this(FNV_FORM_NOSAVE_, s, 0, NULL);
    static uint32_t next_id = 0xFD000000u;
    wrs32(s + 0xc, next_id++);
    char *tr = fme_translate(src);
    int ok = compile(s, tr);
    if (!ok || getenv("FME_SHOW_TRANSLATION")) fx->log("script from source: %s\n%s", ok ? "compiled" : "FAILED", tr);
    free(tr);
    return ok ? s : 0;
}
// the compiler checked against the GECK's: every script of a plugin that ships both its source and its compiled data
// (with NVSE's compiler) compiled again from the source here, and the two compared (the autorun's @compare plugin)
static int mod_index_loaded(const char *name) {
    uint32_t d = rds32(FNV_DATA_HANDLER);
    if (!d) return -1;
    for (uint32_t i = 0; i < rds32(d + 0x218) && i < 255; i++) {
        uint32_t f = rds32(d + 0x21c + 4 * i);
        if (f && !strcasecmp((const char *)gp(f + 0x20), name)) return (int)rds8(f + 0x40c);
    }
    return -1;
}
// how a script declares a variable (NVSE's types: 0 float, 1 integer, 2 string, 3 array, 4 ref), -1 if its source
// isn't at hand: the compiled variable list only tells integers from the rest
int fme_declared_type(uint32_t script, const char *name) {
    const char *src = rds32(script + 0x2c) ? (const char *)gp(rds32(script + 0x2c)) : NULL;
    for (int t = 0; !src && t < ntexts; t++)
        if (texts[t].id == rds32(script + 0xc)) src = texts[t].text;
    for (int t = 0; !src && t < nsources; t++)
        if (sources[t].id == rds32(script + 0xc)) src = sources[t].text;
    if (!src) return -1;
    static const char *types[] = {"short", "long", "int", "float", "ref", "reference", "array_var", "string_var"};
    static const int nv[] = {1, 1, 1, 0, 4, 4, 3, 2};
    size_t nl = strlen(name);
    for (const char *l = src; *l;) {
        const char *e = strpbrk(l, "\r\n");
        if (!e) e = l + strlen(l);
        const char *p = l;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        for (size_t t = 0; t < 8; t++)
            if (word_is(p, types[t])) {
                const char *v = p + strlen(types[t]);
                while (v < e && (*v == ' ' || *v == '\t'))
                    v++;
                if ((size_t)(e - v) >= nl && !strncasecmp(v, name, nl) &&
                    !(isalnum((unsigned char)v[nl]) || v[nl] == '_'))
                    return nv[t];
            }
        l = *e ? e + 1 : e;
    }
    return -1;
}
// for @compare: the source with its variables declared in the order of the compiled script's variable ids (the GECK
// keeps ids across edits, so they aren't in the order of the text), unused ids filled with placeholders
static char *reorder_decls(uint32_t orig, const char *src) {
    static const char *types[] = {"short", "long", "int", "float", "ref", "reference", "array_var", "string_var"};
    typedef struct {
        char kw[12], name[64];
        uint32_t id;
    } D;
    D *d = NULL;
    int nd = 0;
    uint32_t maxid = 0;
    size_t cap = strlen(src) * 2 + 65536, on = 0;
    char *body = malloc(cap), *out = malloc(cap * 2);
    for (const char *l = src; *l;) {
        const char *e = strpbrk(l, "\n");
        if (!e) e = l + strlen(l);
        const char *p = l;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        int isdecl = 0;
        for (size_t t = 0; t < 8 && !isdecl; t++)
            if (word_is(p, types[t])) {
                const char *v = p + strlen(types[t]);
                while (v < e && (*v == ' ' || *v == '\t'))
                    v++;
                const char *ve = v;
                while (ve < e && (isalnum((unsigned char)*ve) || *ve == '_'))
                    ve++;
                if (ve > v) {
                    d = realloc(d, sizeof *d * (size_t)(nd + 1));
                    snprintf(d[nd].kw, 12, "%s", types[t]);
                    snprintf(d[nd].name, 64, "%.*s", (int)(ve - v), v);
                    d[nd].id = 0;
                    for (uint32_t n = orig + 0x4c; n; n = rds32(n + 4)) {
                        uint32_t vi = rds32(n);
                        if (vi && rds32(vi + 0x18) && !strcasecmp((const char *)gp(rds32(vi + 0x18)), d[nd].name))
                            d[nd].id = rds32(vi);
                    }
                    if (d[nd].id > maxid) maxid = d[nd].id;
                    nd++;
                    isdecl = 1;
                }
            }
        if (!isdecl) {
            memcpy(body + on, l, (size_t)(e - l));
            on += (size_t)(e - l);
        }
        body[on++] = '\n';
        l = *e ? e + 1 : e;
    }
    body[on] = 0;
    // "scn name" stays first
    const char *b = body;
    while (*b == '\n' || *b == '\r' || *b == ' ' || *b == '\t')
        b++;
    const char *first = strpbrk(b, "\n");
    size_t o = 0;
    if (first) {
        memcpy(out, b, (size_t)(first - b + 1));
        o = (size_t)(first - b + 1);
        b = first + 1;
    }
    for (uint32_t id = 1; id <= maxid && id < 4000; id++) {
        int k = -1;
        for (int i = 0; i < nd; i++)
            if (d[i].id == id) k = i;
        if (k >= 0)
            o += (size_t)sprintf(out + o, "%s %s\n", d[k].kw, d[k].name);
        else
            o += (size_t)sprintf(out + o, "short fme_pad_%u\n", id);
    }
    for (int i = 0; i < nd; i++)
        if (!d[i].id) o += (size_t)sprintf(out + o, "%s %s\n", d[i].kw, d[i].name);
    strcpy(out + o, b);
    free(body);
    free(d);
    return out;
}
void fme_compare_scripts(const char *plugin) {
    int moved = 0;
    fx = fme_api();
    build_edids();
    int mi = mod_index_of(plugin), same = 0, diff = 0, failed = 0, notext = 0;
    if (mi < 0) {
        fx->log("C %s: not loaded", plugin);
        return;
    }
    for (int i = 0; i < nloaded; i++) {
        uint32_t sc = loaded[i];
        if ((rds32(sc + 0xc) >> 24) != (uint32_t)mi) continue;
        uint32_t text = rds32(sc + 0x2c), data = rds32(sc + 0x30), n = rds32(sc + 0x20);
        if (!data || !n) continue;
        const char *src = text ? (const char *)gp(text) : NULL;
        for (int t = 0; !src && t < ntexts; t++)
            if (texts[t].id == rds32(sc + 0xc)) src = texts[t].text;
        if (!src) {
            notext++;
            continue;
        }
        if (getenv("FME_COMPARE_TRACE")) fx->log("C %08X: compiling", rds32(sc + 0xc));
        char *ordered = reorder_decls(sc, src);
        uint32_t mine = fme_script_from_source(ordered);
        free(ordered);
        if (!mine) {
            failed++;
            fx->log("C %08X: didn't compile: %s", rds32(sc + 0xc),
                    fme_compile_error_text()[0] ? fme_compile_error_text() : "(no error was reported)");
            continue;
        }
        uint32_t m = rds32(mine + 0x20);
        const uint8_t *a = gp(rds32(mine + 0x30)), *b = gp(data);
        // line by line (opcode, length, data); a begin line's block length (data bytes 2-5) follows from the rest
        uint32_t pa = 0, pb = 0;
        int bad = 0, nbad = 0, lineno = 0;
        int outside = 0;
        for (uint32_t q = 0; q + 5 <= m; q++)
            if (a[q] == 0x3a && a[q + 1] == 0x15 && a[q + 2] == 9 && a[q + 3] == 0 && a[q + 4] == 0xFE) {
                outside = 1;
                break;
            }
        while (pa + 4 <= m && pb + 4 <= n) {
            uint32_t la = 4u + (uint32_t)(a[pa + 2] | a[pa + 3] << 8), lb = 4u + (uint32_t)(b[pb + 2] | b[pb + 3] << 8);
            lineno++;
            if (a[pa] == 0x1c && a[pa + 1] == 0) la = 4;   // "reference." before a command: its index, no length
            if (b[pb] == 0x1c && b[pb + 1] == 0) lb = 4;
            if (pa + la > m || pb + lb > n) {
                bad = 1;
                break;
            }
            int eq = la == lb && !memcmp(a + pa, b + pb, la);
            // a long eval inside if / elseif is kept outside the script on the port (0xFE, address, length: the game's own
            // compiler holds 64 bytes there): compared as if it were in the line, like the original. From then on the
            // lines' jump distances differ by what was moved out, so those fields are skipped.
            if (!eq && (a[pa] == 0x16 || a[pa] == 0x17) && a[pa + 1] == 0 && la >= 23 && lb > la) {
                for (uint32_t q = 8; q + 13 <= la; q++)
                    if (a[pa + q] == 0x3a && a[pa + q + 1] == 0x15 && a[pa + q + 2] == 9 && a[pa + q + 3] == 0 &&
                        a[pa + q + 4] == 0xFE) {
                        uint32_t g, gn;
                        memcpy(&g, a + pa + q + 5, 4);
                        memcpy(&gn, a + pa + q + 9, 4);
                        if (lb != la - 9 + gn || gn > 2000) break;
                        uint8_t tmp[2300];
                        memcpy(tmp, a + pa, q + 2);
                        tmp[q + 2] = (uint8_t)gn;
                        tmp[q + 3] = (uint8_t)(gn >> 8);
                        memcpy(tmp + q + 4, gp(g), gn);
                        memcpy(tmp + q + 4 + gn, a + pa + q + 13, la - q - 13);
                        uint32_t nl = lb - 4, el = (uint32_t)(tmp[6] | tmp[7] << 8) - 9 + gn;
                        tmp[2] = (uint8_t)nl;
                        tmp[3] = (uint8_t)(nl >> 8);
                        tmp[6] = (uint8_t)el;
                        tmp[7] = (uint8_t)(el >> 8);
                        if (!memcmp(tmp, b + pb, 4) && !memcmp(tmp + 6, b + pb + 6, lb - 6)) eq = 1;
                        break;
                    }
            }
            if (!eq && outside && la == lb && a[pa + 1] == 0 && (a[pa] == 0x16 || a[pa] == 0x17 || a[pa] == 0x18) &&
                la >= 6 && !memcmp(a + pa, b + pb, 4) && !memcmp(a + pa + 6, b + pb + 6, la - 6))
                eq = 1;
            if (!eq && outside && la == lb && a[pa] == 0x3b && a[pa + 1] == 0x15 && la >= 8 &&
                !memcmp(a + pa, b + pb, 4) && !memcmp(a + pa + 8, b + pb + 8, la - 8))
                eq = 1;
            if (!eq && la == lb && a[pa] == 0x10 && a[pa + 1] == 0 && la >= 10 && !memcmp(a + pa, b + pb, 6) &&
                !memcmp(a + pa + 10, b + pb + 10, la - 10))
                eq = 1;
            if (!eq && nbad++ < 3) {
                char ha[700] = "", hb[700] = "";
                int oa = 0, ob = 0;
                for (uint32_t q = 0; q < la && oa < 690; q++)
                    oa += snprintf(ha + oa, sizeof ha - (size_t)oa, "%02x", a[pa + q]);
                for (uint32_t q = 0; q < lb && ob < 690; q++)
                    ob += snprintf(hb + ob, sizeof hb - (size_t)ob, "%02x", b[pb + q]);
                fx->log("C %08X: line %d differs:\n  ours   %s\n  theirs %s", rds32(sc + 0xc), lineno, ha, hb);
            }
            if (!eq) bad = 1;
            pa += la;
            pb += lb;
        }
        if (pa != m || pb != n) bad = 1;
        if (bad)
            diff++;
        else {
            same++;
            if (outside) moved++;
        }
    }
    fx->log(
        "C %s: %d the same (%d of them with long expressions kept outside the script), %d different, %d didn't compile, %d without source in memory",
        plugin, same, moved, diff, failed, notext);
}
// A lambda: its text compiled as a script of its own that shares the enclosing script's variables and references
// (the lists of the compile in progress are lent to this one and taken back). Returns its compiled data.
uint32_t fme_compile_lambda(uint32_t parent_cd, const char *text, uint32_t *len) {
    uint32_t one = 1, con = fx->call(FNV_CONSOLE, 1, &one), compiler = con ? rds32(con) : 0;
    *len = 0;
    if (!compiler) return 0;
    char *inner = extract_lambdas(text);   // functions inside this one
    uint32_t s2 = gcalloc(1, 0x54), cd = gcalloc(1, CD_SIZE), t = gstrdup(inner);
    free(inner);
    fx->call_this(FNV_SCRIPT_CTOR_, s2, 0, NULL);
    fx->call_this(FNV_FORM_NOSAVE_, s2, 0, NULL);
    fx->call_this(FNV_CD_CTOR, cd, 0, NULL);
    wrs32(cd + 0x00, t);
    wrs32(cd + 0x08, 0);
    wrs8(cd + 0x18, 1);
    wrs32(cd + 0x4c, s2);
    wrs32(cd + 0x28, rds32(parent_cd + 0x28));
    wrs32(cd + 0x2c, rds32(parent_cd + 0x2c));
    wrs32(cd + 0x34, rds32(parent_cd + 0x34));
    wrs32(cd + 0x38, rds32(parent_cd + 0x38));
    // ScriptCompiler::Compile (0x5aeb90) reloads cd+0x34 and cd+0x38..0x39 from s2->info (+0x24, +0x28).
    wrs32(s2 + 0x24, rds32(parent_cd + 0x34));
    wrs32(s2 + 0x28, rds32(parent_cd + 0x38));
    memcpy(gp(cd + 0x3c), gp(parent_cd + 0x3c), 16);
    uint32_t jump = rds32(0x011cadbcu);   // the compiler's note of the begin block being compiled
    uint32_t a[2] = {s2, cd};
    int ok = (int)(fx->call_this(FNV_COMPILE, compiler, 2, a) & 0xff);
    if (!ok) fx->log("source function failed to compile: %.480s", (const char *)gp(t));
    wrs32(0x011cadbcu, jump);
    wrs32(parent_cd + 0x28, rds32(cd + 0x28));
    wrs32(parent_cd + 0x2c, rds32(cd + 0x2c));
    wrs32(parent_cd + 0x34, rds32(cd + 0x34));
    memcpy(gp(parent_cd + 0x3c), gp(cd + 0x3c), 16);
    memset(gp(cd + 0x3c), 0, 16);
    fx->call_this(FNV_CD_DTOR, cd, 0, NULL);
    gfree(cd);
    gfree(t);
    if (!ok || !rds32(s2 + 0x20)) return 0;
    *len = rds32(s2 + 0x20);
    return rds32(s2 + 0x30);
}
// The game's expression converter can only copy 64 bytes per command.
// Use the same out-of-line representation as fme_compile.c for a compiled
// "if eval ..." too. Keep the line length and all branch offsets intact.
static void relocate_long_evals(uint32_t data, uint32_t size) {
    if (!data || size > UINT32_MAX - data) return;
    for (uint32_t at = 0; size - at >= 4;) {
        uint32_t op = rds16(data + at);
        if (op == 0x1c) {   // reference prefix
            at += 4;
            if (size - at < 4) return;
            op = rds16(data + at);
        }
        uint32_t n = rds16(data + at + 2);
        at += 4;
        if (n > size - at) return;
        uint32_t p = data + at;
        at += n;
        if ((op != 0x16 && op != 0x18) || n <= 58 || rds16(p + 2) != n - 4 ||
            rds8(p + 4) != ' ' || rds8(p + 5) != 'X' || rds16(p + 6) != 0x153a ||
            rds16(p + 8) != n - 10 || rds8(p + 10) != 1 || rds16(p + 11) != n - 11) continue;
        uint32_t blob = gcalloc(1, n - 10);
        if (!blob) return;
        memcpy(gp(blob), gp(p + 10), n - 10);
        wrs16(p + 2, 15);
        wrs16(p + 8, 9);
        wrs8(p + 10, 0xfe);
        wrs32(p + 11, blob);
        wrs32(p + 15, n - 10);
    }
}
void fme_compile_sources(void) {
    fx = fme_api();
    build_edids();
    for (int i = 0; i < nloaded; i++) {
        uint32_t sc = loaded[i];
        if (sc && rds8(sc + 4) == 17 && fx->lookup_form(rds32(sc + 0xc)) == sc)
            relocate_long_evals(rds32(sc + 0x30), rds32(sc + 0x20));
    }
    for (int i = 0; i < nsources; i++) {
        uint32_t sc = fx->lookup_form(sources[i].id);
        if (!sc || rds8(sc + 4) != 17 /* SCPT */) {
            fx->log("source script %08X: no such script", sources[i].id);
            continue;
        }
        if (rds32(sc + 0x20)) continue;   // compiled already
        char *tr = fme_translate(sources[i].text);
        int ok = compile(sc, tr);
        // ScriptRunner::Run only runs scripts with form flag 0x8 (set for scripts whose compiled data loaded from the plugin)
        if (ok) fme_watch_script = sc;
        fx->log("source script %08X: %s (%u bytes, %u variables, %u references)", sources[i].id,
                ok ? "compiled" : "FAILED", rds32(sc + 0x20), rds32(sc + 0x18), rds32(sc + 0x1c));
        fx->log("  header %08x %08x %08x %08x %08x  text %08x data %08x vars-list %08x %08x", rds32(sc + 0x18),
                rds32(sc + 0x1c), rds32(sc + 0x20), rds32(sc + 0x24), rds32(sc + 0x28), rds32(sc + 0x2c),
                rds32(sc + 0x30), rds32(sc + 0x4c), rds32(sc + 0x50));
        // quests running it made their variables when the script had none: new ones (Script::CloneLocals, thiscall)
        for (int q = 0; ok && q < nqscripts; q++)
            if (qscripts[q].script == sources[i].id) {
                uint32_t quest = fx->lookup_form(qscripts[q].quest);
                if (quest && rds8(quest + 4) == 71 /* QUST */) {
                    fx->log(
                        "  quest %08X before: script owner %08x delay %g buffer %g, quest flags %02x delay %g locals %08x",
                        qscripts[q].quest, rds32(sc + 0x40), rdsf(sc + 0x38), rdsf(sc + 0x3c), rds8(quest + 0x3c),
                        rdsf(quest + 0x40), rds32(quest + 0x5c));
                    wrs32(quest + 0x5c, fx->call_this(0x005abf60u, sc, 0, NULL));   // the quest's variables
                    wrs32(sc + 0x40, quest);                                        // Script: its quest, its delay
                    wrsf(sc + 0x38, rdsf(quest + 0x40));
                }
            }
        if (getenv("FME_SHOW_TRANSLATION")) {
            char hex[1200];
            size_t o = 0;
            uint32_t d = rds32(sc + 0x30), n = rds32(sc + 0x20);
            for (uint32_t k = 0; k < n && o + 3 < sizeof hex; k++)
                o += snprintf(hex + o, sizeof hex - o, "%02x", rds8(d + k));
            fx->log("  compiled: %s", hex);
        }
        if (!ok || getenv("FME_SHOW_TRANSLATION")) fx->log("translated source:\n%s", tr);
        free(tr);
    }
}
// After a save is loaded. Loading reads every plugin's scripts again, so a script shipped as source text is back to
// what its plugin holds: nothing compiled, no quest (seen: data length 55 -> 0, its quest -> 0), and its quest no
// longer runs it. Compiled again here, on the first frame after the load, before any script runs. Its quest gets
// variables matching the compiled script, with the values the save restored into the ones it had (same ids).
uint32_t fme_find_var(uint32_t locals, uint32_t id);   // fme_expr.c
void fme_compile_sources_after_load(void) {
    if (!nsources) return;
    fx = fme_api();
    for (int i = 0; i < nsources; i++) {
        uint32_t sc = fx->lookup_form(sources[i].id);
        if (!sc || rds8(sc + 4) != 17 /* SCPT */ || rds32(sc + 0x20)) continue;   // gone, or still compiled
        char *tr = fme_translate(sources[i].text);
        int ok = compile(sc, tr);
        free(tr);
        int kept = 0;
        for (int q = 0; ok && q < nqscripts; q++)
            if (qscripts[q].script == sources[i].id) {
                uint32_t quest = fx->lookup_form(qscripts[q].quest);
                if (!quest || rds8(quest + 4) != 71 /* QUST */) continue;
                uint32_t old = rds32(quest + 0x5c), fresh = fx->call_this(0x005abf60u, sc, 0, NULL);
                for (uint32_t node = old ? rds32(old + 0xc) : 0; node && fresh; node = rds32(node + 4)) {
                    uint32_t v = rds32(node), nv = v ? fme_find_var(fresh, rds32(v)) : 0;
                    if (nv) {
                        wrs32(nv + 8, rds32(v + 8));
                        wrs32(nv + 12, rds32(v + 12));
                        kept++;
                    }
                }
                if (fresh) wrs32(quest + 0x5c, fresh);   // the old list is left as it is (something may still hold it)
                wrs32(sc + 0x40, quest);
                wrsf(sc + 0x38, rdsf(quest + 0x40));
            }
        fx->log("source script %08X: compiled again after the load: %s (%d saved values kept)", sources[i].id,
                ok ? "compiled" : "FAILED", kept);
    }
}
