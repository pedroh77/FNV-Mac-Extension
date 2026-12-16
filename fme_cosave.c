// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// FME's co-save: what scripts keep outside the game's own save. String variables, array variables and the permanent
// auxiliary variables are written to "<save>.fme" next to "<save>.fos" when the game saves, and put back when that
// save loads, as NVSE and JIP LN do with their co-save on Windows. Loading a save without one starts with none of
// them, like a save made without the script extender.
// A text file: the load order at the time (forms and owners are stored by mod index and remapped by mod name), then
//   S <id> <mod> <text>                      a string
//   A <id> <kind> <mod> <count>              an array, followed by its elements
//   E <key> <value>                          N:number F:form id S:text A:array id
//   X <owner form> <mod> <name> <count>      an auxiliary variable, followed by V <value> lines
// Text is %XX-escaped. hooks.txt: BGSSaveLoadGame::SaveGame and LoadGame, which get the save's name.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "rt32.h"
#include "fme.h"
#include "fme_arrays.h"

const FMEInterface *fme_api(void);
uint32_t fme_arr_count(void);
void fme_arr_clear_all(void);
Arr *fme_arr_put(uint32_t id, int kind, uint8_t mod);
uint32_t fme_str_count(void);
const char *fme_str_get(uint32_t id);
int fme_str_mod(uint32_t id);
void fme_str_clear_all(void);
void fme_str_put(uint32_t id, const char *s, uint8_t mod);
int fme_aux_count(void);
int fme_aux_info(int i, uint32_t *owner, uint8_t *mod, const char **name, int *n);
int fme_aux_value(int i, int k, int *type, double *num, const char **text);
void fme_aux_clear_saved(void);
void fme_aux_put(uint32_t owner, uint8_t mod, const char *name, int type, double num, const char *text);
int fme_xstat_count(void);
const char *fme_xstat_name(int i);
int32_t fme_xstat_val(int i);
void fme_xstat_clear(void);
void fme_xstat_set(const char *name, int32_t val);

static void esc(FILE *f, const char *s) {
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch <= 0x20 || ch == '%' || ch >= 0x7f)
            fprintf(f, "%%%02X", ch);
        else
            fputc(ch, f);
    }
}
static char *unesc(char *s) {
    char *o = s, *r = s;
    while (*r) {
        if (r[0] == '%' && r[1] && r[2]) {
            char h[3] = {r[1], r[2], 0};
            *o++ = (char)strtoul(h, NULL, 16);
            r += 3;
        } else
            *o++ = *r++;
    }
    *o = 0;
    return s;
}
static int save_path(const char *name, char *out, size_t n) {
    if (!name || !name[0] || strlen(name) > 200) return 0;
    for (const char *p = name; *p; p++)
        if ((unsigned char)*p < 0x20) return 0;
    char win[600];
    snprintf(win, sizeof win, "C:\\Users\\Player\\Documents\\My Games\\FalloutNV\\Saves\\%s.fme", name);
    rt_host_path(win, out, n);
    return 1;
}
static uint32_t mod_count(void) {
    uint32_t d = rds32(0x011c3f2cu);
    return d ? rds32(d + 0x218) : 0;
}
static const char *mod_name(uint32_t i) {
    uint32_t d = rds32(0x011c3f2cu), f = d && i < rds32(d + 0x218) ? rds32(d + 0x21c + 4u * i) : 0;
    return f ? (const char *)gp(f + 0x20) : NULL;
}
static void put_val(FILE *f, const Val *v) {
    if (v->type == V_NUM)
        fprintf(f, "N:%.17g", v->n);
    else if (v->type == V_FORM)
        fprintf(f, "F:%08X", v->form);
    else if (v->type == V_STR) {
        fputs("S:", f);
        esc(f, v->s);
    } else if (v->type == V_ARR)
        fprintf(f, "A:%u", v->arr);
    else
        fputs("N:0", f);
}

void fme_cosave_save(const char *name) {
    const FMEInterface *fx = fme_api();
    char path[1400], tmp[1410];
    if (getenv("FME_NO_COSAVE") || !save_path(name, path, sizeof path)) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        fx->log("co-save: can't write %s", tmp);
        return;
    }
    fprintf(f, "FME-COSAVE 1\n");
    for (uint32_t i = 0; i < mod_count() && i < 255; i++) {
        fprintf(f, "M %u ", i);
        esc(f, mod_name(i));
        fputc('\n', f);
    }
    uint32_t ns = 0, na = 0;
    int nx = 0;
    for (uint32_t id = 1; id <= fme_str_count(); id++) {
        const char *s = fme_str_get(id);
        if (!s) continue;
        fprintf(f, "S %u %d ", id, fme_str_mod(id));
        esc(f, s);
        fputc('\n', f);
        ns++;
    }
    for (uint32_t id = 1; id <= fme_arr_count(); id++) {
        Arr *a = fme_arr(id);
        if (!a) continue;
        fprintf(f, "A %u %d %d %u\n", id, a->kind, a->mod, a->n);
        na++;
        for (uint32_t k = 0; k < a->n; k++) {
            fputs("E ", f);
            put_val(f, &a->el[k].key);
            fputc(' ', f);
            put_val(f, &a->el[k].v);
            fputc('\n', f);
        }
    }
    for (int i = 0; i < fme_aux_count(); i++) {
        uint32_t owner;
        uint8_t mod;
        const char *nm;
        int n;
        if (!fme_aux_info(i, &owner, &mod, &nm, &n)) continue;
        fprintf(f, "X %08X %d ", owner, mod);
        esc(f, nm);
        fprintf(f, " %d\n", n);
        nx++;
        for (int k = 0; k < n; k++) {
            int t;
            double d;
            const char *s;
            fme_aux_value(i, k, &t, &d, &s);
            if (t == 3) {
                fputs("V S:", f);
                esc(f, s);
                fputc('\n', f);
            } else
                fprintf(f, "V %s:%.17g\n", t == 2 ? "F" : "N", d);
        }
    }
    for (int i = 0; i < fme_xstat_count(); i++) {
        const char *sn = fme_xstat_name(i);
        if (!sn || !*sn) continue;
        fputs("C ", f);
        esc(f, sn);
        fprintf(f, " %d\n", (int)fme_xstat_val(i));
    }
    fprintf(f, "END\n");
    fclose(f);
    rename(tmp, path);
    fx->log("co-save written: %s (%u strings, %u arrays, %d auxiliary variables)", path, ns, na, nx);
}

static uint8_t modmap[256];   // a mod index in the file -> now (0xfe: that mod is not loaded)
static uint32_t map_form(uint32_t id) {
    uint8_t m = modmap[id >> 24];
    return m == 0xfe ? 0 : ((uint32_t)m << 24) | (id & 0x00ffffffu);
}
static Val get_val(char *tok) {
    Val v = {.type = V_NUM, .n = 0};
    if (!tok || !tok[0] || tok[1] != ':') return v;
    char *p = tok + 2;
    if (tok[0] == 'N')
        v.n = strtod(p, NULL);
    else if (tok[0] == 'F') {
        v.type = V_FORM;
        v.form = map_form((uint32_t)strtoul(p, NULL, 16));
    } else if (tok[0] == 'S') {
        v.type = V_STR;
        v.s = unesc(p);
    } else if (tok[0] == 'A') {
        v.type = V_ARR;
        v.arr = (uint32_t)strtoul(p, NULL, 10);
    }
    return v;
}
void fme_cosave_load(const char *name) {
    const FMEInterface *fx = fme_api();
    char path[1400];
    if (getenv("FME_NO_COSAVE") || !save_path(name, path, sizeof path)) return;
    fme_str_clear_all();
    fme_arr_clear_all();
    fme_aux_clear_saved();
    fme_xstat_clear();
    FILE *f = fopen(path, "r");
    if (!f) {
        size_t n = strlen(path);
        if (n > 4 && n + 2 < sizeof path) {
            strcpy(path + n - 4, ".fnvx");
            f = fopen(path, "r");
        }
    }   // a co-save from before the rename (".fnvx")
    if (!f) {
        fx->log("co-save: none for \"%s\" (strings, arrays and saved auxiliary variables start empty)", name);
        return;
    }
    size_t cap = 1 << 16;
    char *line = malloc(cap);
    uint32_t ns = 0, na = 0, cur = 0;
    int nx = 0;
    for (int i = 0; i < 256; i++)
        modmap[i] = 0xfe;
    modmap[0xff] = 0xff;
    uint32_t xo = 0;
    uint8_t xm = 0;
    char xn[64] = "";
    while (fgets(line, (int)cap, f)) {
        size_t l = strlen(line);
        while (l + 1 == cap && line[l - 1] != '\n') {
            cap *= 2;
            line = realloc(line, cap);
            if (!fgets(line + l, (int)(cap - l), f)) break;
            l = strlen(line);
        }
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r'))
            line[--l] = 0;
        char *sv = NULL, *t0 = strtok_r(line, " ", &sv);
        if (!t0) continue;
        if (!strcmp(t0, "M")) {
            char *i = strtok_r(NULL, " ", &sv), *n = strtok_r(NULL, " ", &sv);
            if (!i || !n) continue;
            unesc(n);
            for (uint32_t k = 0; k < mod_count(); k++) {
                const char *m = mod_name(k);
                if (m && !strcasecmp(m, n)) modmap[strtoul(i, NULL, 10) & 0xff] = (uint8_t)k;
            }
        } else if (!strcmp(t0, "S")) {
            char *i = strtok_r(NULL, " ", &sv), *m = strtok_r(NULL, " ", &sv), *s = strtok_r(NULL, " ", &sv);
            if (!i || !m) continue;
            uint8_t mm = modmap[strtoul(m, NULL, 10) & 0xff];
            fme_str_put((uint32_t)strtoul(i, NULL, 10), s ? unesc(s) : "", mm == 0xfe ? 0xff : mm);
            ns++;
        } else if (!strcmp(t0, "A")) {
            char *i = strtok_r(NULL, " ", &sv), *k = strtok_r(NULL, " ", &sv), *m = strtok_r(NULL, " ", &sv);
            if (!i || !k || !m) {
                cur = 0;
                continue;
            }
            uint8_t mm = modmap[strtoul(m, NULL, 10) & 0xff];
            cur = (uint32_t)strtoul(i, NULL, 10);
            if (!fme_arr_put(cur, atoi(k), mm == 0xfe ? 0xff : mm))
                cur = 0;
            else
                na++;
        } else if (!strcmp(t0, "E") && cur) {
            char *k = strtok_r(NULL, " ", &sv), *v = strtok_r(NULL, " ", &sv);
            Val kv = get_val(k), vv = get_val(v);
            Arr *a = fme_arr(cur);
            if (a && a->kind == ARR_ARRAY)
                fme_arr_push(cur, &vv);
            else
                fme_arr_set(cur, &kv, &vv);
        } else if (!strcmp(t0, "X")) {
            char *o = strtok_r(NULL, " ", &sv), *m = strtok_r(NULL, " ", &sv), *n = strtok_r(NULL, " ", &sv);
            if (!o || !m || !n) {
                xn[0] = 0;
                continue;
            }
            uint8_t mm = modmap[strtoul(m, NULL, 10) & 0xff];
            xo = map_form((uint32_t)strtoul(o, NULL, 16));
            xm = mm;
            snprintf(xn, sizeof xn, "%s", unesc(n));
            nx++;
            if (mm == 0xfe || !xo) xn[0] = 0;
        } else if (!strcmp(t0, "V") && xn[0]) {
            char *v = strtok_r(NULL, " ", &sv);
            if (!v || v[1] != ':') continue;
            if (v[0] == 'S')
                fme_aux_put(xo, xm, xn, 3, 0, unesc(v + 2));
            else if (v[0] == 'F')
                fme_aux_put(xo, xm, xn, 2, map_form((uint32_t)strtod(v + 2, NULL)), NULL);
            else
                fme_aux_put(xo, xm, xn, 1, strtod(v + 2, NULL), NULL);
        } else if (!strcmp(t0, "C")) {
            char *n = strtok_r(NULL, " ", &sv), *v = strtok_r(NULL, " ", &sv);
            if (n && v) fme_xstat_set(unesc(n), (int32_t)strtol(v, NULL, 10));
        }
    }
    free(line);
    fclose(f);
    fx->log("co-save read: %s (%u strings, %u arrays, %d auxiliary variables)", path, ns, na, nx);
}
// hooks.txt: the entries of BGSSaveLoadGame::SaveGame and LoadGame; the first argument is the save's name
static const char *name_arg(CPU *c) {
    uint32_t p = rds32(c->esp + 4);
    if (p < 0x10000) return NULL;
    const char *s = (const char *)gp(p);
    int l = 0;
    while (l < 200 && s[l] >= 0x20 && s[l] != 0x7f)
        l++;
    return l > 0 && l < 200 && s[l] == 0 ? s : NULL;
}
void fme_on_save_game(CPU *c) {
    const char *n = name_arg(c);
    if (n) {
        void fme_event_save_name(CPU *, const char *, const char *);
        char name[260];
        snprintf(name, sizeof name, "%s", n);
        fme_cosave_save(n);
        fme_event_save_name(c, "savegame", name);   // NVSE's event for a save (fme_expr.c)
    } else
        fme_api()->log("co-save: the save's name was not found; nothing written");
}
void fme_cosave_on_load(CPU *c) {
    const char *n = name_arg(c);
    if (n) fme_cosave_load(n);
}
