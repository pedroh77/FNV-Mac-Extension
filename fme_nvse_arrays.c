// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible array variables and the commands that return them.
// An array is an ID in a script variable. Kinds: Array (keys 0..n-1), Map (number keys), StringMap (text keys).
// Elements hold a number, a form (its form ID), text or another array (its ID). The store is ordered by key.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "rt32.h"
#include "fme.h"
#include "fme_arrays.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
uint32_t fme_component(uint32_t form, const char *cls);
int rt_dinput_key_down(int dik);
int fnv_input_disabled(int key);
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_REFR = 58, FT_LAST_REF = 64, FT_FLST = 85, FT_FACT = 8 };
static int is_ref(uint32_t f) {
    return f && FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF;
}
static double num(const FMEArg *a) {
    return a->type == FME_PARAM_FLOAT ? a->f : (double)(int32_t)a->u;
}
#define A(n)                                                                                                           \
    FMEArg a[n];                                                                                                       \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    {                                                                                                                  \
        int k_ = nvse_param_count(c->opcode);                                                                          \
        if (k_ > n) k_ = n;                                                                                            \
        if (k_ && !fx->extract_args(c, a, k_)) return 1;                                                               \
    }

// ---- the store ----
static Arr **arrs;
static uint32_t narrs, caparrs, free_hint;
Arr *fme_arr(uint32_t id) {
    return id && id <= narrs ? arrs[id - 1] : NULL;
}
uint32_t fme_arr_new(int kind, uint8_t mod) {
    uint32_t i = free_hint;
    while (i < narrs && arrs[i])
        i++;
    if (i == narrs) {
        if (narrs == caparrs) {
            caparrs = caparrs ? caparrs * 2 : 256;
            arrs = realloc(arrs, sizeof *arrs * caparrs);
        }
        narrs++;
    }
    Arr *a = calloc(1, sizeof *a);
    a->kind = kind;
    a->mod = mod;
    a->refs = 0;
    arrs[i] = a;
    free_hint = i + 1;
    return i + 1;
}
uint32_t fme_arr_count(void) {
    return narrs;
}
void fme_arr_clear_all(void) {
    for (uint32_t id = 1; id <= narrs; id++)
        fme_arr_destroy(id);
    narrs = 0;
    free_hint = 0;
}
void fme_arr_retain(uint32_t id) {
    Arr *a = fme_arr(id);
    if (a && a->refs >= 0) a->refs++;
}
void fme_arr_release(uint32_t id) {
    Arr *a = fme_arr(id);
    if (a && a->refs > 0 && --a->refs == 0) fme_arr_destroy(id);
}
Arr *fme_arr_put(uint32_t id, int kind, uint8_t mod) {   // an array under a given id (the co-save's)
    if (!id || id > 4000000 || kind < ARR_ARRAY || kind > ARR_STRINGMAP) return NULL;
    while (narrs < id) {
        if (narrs == caparrs) {
            caparrs = caparrs ? caparrs * 2 : 256;
            arrs = realloc(arrs, sizeof *arrs * caparrs);
        }
        arrs[narrs++] = NULL;
    }
    if (arrs[id - 1]) fme_arr_destroy(id);
    Arr *a = calloc(1, sizeof *a);
    a->kind = kind;
    a->mod = mod;
    a->refs = -1;
    arrs[id - 1] = a;
    return a;
}
void fme_val_free(Val *v) {
    if (v->type == V_STR) free(v->s);
    v->type = V_NONE;
    v->s = NULL;
}
static Val val_copy(const Val *v) {
    Val o = *v;
    if (v->type == V_STR) o.s = strdup(v->s ? v->s : "");
    return o;
}
void fme_arr_destroy(uint32_t id) {
    Arr *a = fme_arr(id);
    if (!a) return;
    arrs[id - 1] = NULL;
    if (id - 1 < free_hint) free_hint = id - 1;
    for (uint32_t i = 0; i < a->n; i++) {
        if (a->el[i].v.type == V_ARR && a->el[i].v.arr && a->el[i].v.arr != id)
            fme_arr_release(a->el[i].v.arr);
        fme_val_free(&a->el[i].v);
        if (a->el[i].key.type == V_STR) free(a->el[i].key.s);
    }
    free(a->el);
    free(a);
}
static int key_cmp(const Arr *a, const Val *x, const Val *y) {
    if (a->kind == ARR_STRINGMAP) return strcasecmp(x->s ? x->s : "", y->s ? y->s : "");
    return x->n < y->n ? -1 : x->n > y->n ? 1 : 0;
}
int fme_arr_find(const Arr *a, const Val *key, int *at) {   // binary search; *at = where it is or would go
    int lo = 0, hi = (int)a->n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2, c = key_cmp(a, &a->el[m].key, key);
        if (!c) {
            *at = m;
            return 1;
        }
        if (c < 0)
            lo = m + 1;
        else
            hi = m - 1;
    }
    *at = lo;
    return 0;
}
Val *fme_arr_get(uint32_t id, const Val *key) {
    Arr *a = fme_arr(id);
    int at;
    return a && fme_arr_find(a, key, &at) ? &a->el[at].v : NULL;
}
static void arr_insert(Arr *a, int at, const Val *key, const Val *v) {
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 8;
        a->el = realloc(a->el, sizeof *a->el * a->cap);
    }
    memmove(&a->el[at + 1], &a->el[at], sizeof *a->el * (a->n - (uint32_t)at));
    a->el[at].key = val_copy(key);
    a->el[at].v = val_copy(v);
    a->n++;
}
int fme_arr_set(uint32_t id, const Val *key, const Val *v) {
    Arr *a = fme_arr(id);
    if (!a) return 0;
    if (a->kind == ARR_ARRAY && (key->n < 0 || key->n > a->n || key->n != (double)(int64_t)key->n))
        return 0;   // no gaps in an Array
    int at;
    if (fme_arr_find(a, key, &at)) {
        uint32_t old_arr = a->el[at].v.type == V_ARR ? a->el[at].v.arr : 0;
        if (v->type == V_ARR && v->arr) fme_arr_retain(v->arr);
        fme_val_free(&a->el[at].v);
        a->el[at].v = val_copy(v);
        if (old_arr) fme_arr_release(old_arr);
        return 1;
    }
    if (v->type == V_ARR && v->arr) fme_arr_retain(v->arr);
    arr_insert(a, at, key, v);
    return 1;
}
int fme_arr_erase(uint32_t id, const Val *key) {
    Arr *a = fme_arr(id);
    int at;
    if (!a || !fme_arr_find(a, key, &at)) return 0;
    uint32_t old_arr = a->el[at].v.type == V_ARR ? a->el[at].v.arr : 0;
    fme_val_free(&a->el[at].v);
    if (a->el[at].key.type == V_STR) free(a->el[at].key.s);
    memmove(&a->el[at], &a->el[at + 1], sizeof *a->el * (a->n - (uint32_t)at - 1));
    a->n--;
    if (a->kind == ARR_ARRAY)
        for (uint32_t i = (uint32_t)at; i < a->n; i++)
            a->el[i].key.n = i;   // renumber
    if (old_arr) fme_arr_release(old_arr);
    return 1;
}
void fme_arr_push(uint32_t id, const Val *v) {
    Arr *a = fme_arr(id);
    if (!a) return;
    if (v->type == V_ARR && v->arr) fme_arr_retain(v->arr);
    Val k = {.type = V_NUM, .n = a->n};
    arr_insert(a, (int)a->n, &k, v);
}
static void push_form(uint32_t id, uint32_t form) {
    Val v = {.type = V_FORM, .form = form ? FORM_ID(form) : 0};
    fme_arr_push(id, &v);
}
static void push_num(uint32_t id, double n) {
    Val v = {.type = V_NUM, .n = n};
    fme_arr_push(id, &v);
}
static void push_str(uint32_t id, const char *s) {
    Val v = {.type = V_STR, .s = (char *)s};
    fme_arr_push(id, &v);
}
static uint8_t mod_of(const FMECall *c) {
    return c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff;
}
static uint32_t new_array(const FMECall *c, double *r) {
    uint32_t id = fme_arr_new(ARR_ARRAY, mod_of(c));
    *r = id;
    return id;
}

FILE *fme_arr_dump_file;   // ar_DumpF: the lines go to this file instead of the console
#define ARR_OUT(...)                                                                                                   \
    do {                                                                                                               \
        if (fme_arr_dump_file) {                                                                                       \
            fprintf(fme_arr_dump_file, __VA_ARGS__);                                                                   \
            fputc('\n', fme_arr_dump_file);                                                                            \
        } else                                                                                                         \
            fx->console_print(__VA_ARGS__);                                                                            \
    } while (0)
void fme_arr_dump(uint32_t id, int depth) {
    Arr *a = fme_arr(id);
    if (!a) {
        ARR_OUT("array %u: none", id);
        return;
    }
    ARR_OUT("%*s** array %u (%s, %u elements) **", depth * 2, "", id,
            a->kind == ARR_ARRAY ? "Array"
            : a->kind == ARR_MAP ? "Map"
                                 : "StringMap",
            a->n);
    for (uint32_t i = 0; i < a->n && i < 200; i++) {
        char k[64], v[300];
        const Val *e = &a->el[i].v;
        if (a->el[i].key.type == V_STR)
            snprintf(k, sizeof k, "%s", a->el[i].key.s);
        else
            snprintf(k, sizeof k, "%g", a->el[i].key.n);
        switch (e->type) {
        case V_NUM: snprintf(v, sizeof v, "%g", e->n); break;
        case V_FORM: snprintf(v, sizeof v, "%08X", e->form); break;
        case V_STR: snprintf(v, sizeof v, "\"%s\"", e->s); break;
        case V_ARR: snprintf(v, sizeof v, "(array %u)", e->arr); break;
        default: snprintf(v, sizeof v, "(none)"); break;
        }
        ARR_OUT("%*s[%s] : %s", depth * 2, "", k, v);
    }
}

// ---- commands ----
static int c_ar_construct(const FMECall *c, double *r) {
    A(1) int kind = !strcasecmp(a[0].s, "StringMap") ? ARR_STRINGMAP : !strcasecmp(a[0].s, "Map") ? ARR_MAP : ARR_ARRAY;
    *r = fme_arr_new(kind, mod_of(c));
    return 1;
}
static int c_ar_null(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}
static int c_ar_dumpid(const FMECall *c, double *r) {
    A(1) fme_arr_dump((uint32_t)(int64_t)num(&a[0]), 0);
    return 1;
}

static uint32_t base_of(const FMECall *c, uint32_t f) {
    f = f ? f : c->this_obj;
    return is_ref(f) ? rds32(f + 0x20) : f;
}
static uint32_t abd(uint32_t f) {
    return f ? fme_component(f, "TESActorBaseData") : 0;
}
static int c_base_factions(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), d = abd(base_of(c, a[0].u));
    if (!d) return 1;
    for (uint32_t m = d + 0x2c; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(rds32(m)));
    return 1;
}
static int c_base_ranks(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), d = abd(base_of(c, a[0].u));
    if (!d) return 1;
    for (uint32_t m = d + 0x2c; m; m = rds32(m + 4))
        if (rds32(m)) push_num(id, (int8_t)rds8(rds32(m) + 4));
    return 1;
}
static int c_base_packages(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), f = base_of(c, a[0].u), ai = f ? fme_component(f, "TESAIForm") : 0;
    if (!ai) return 1;
    for (uint32_t m = ai + 0x18; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(m));
    return 1;
}
// ---- lists of a race, a faction and an actor's current factions (behaviour from xNVSE's source, Commands_Misc.cpp;
// written here). TESRace: hairs +0x8c, eyes +0xa8. An actor's faction changes: ExtraFactionChanges (0x5e), a list of
// {faction, rank} through +0xc; a negative rank there means "removed from the faction".
static int race_list(const FMECall *c, double *r, uint32_t off) {
    A(1) uint32_t id = new_array(c, r), race = a[0].u;
    if (!race || FORM_TYPE(race) != 0x0c) return 1;
    for (uint32_t m = race + off; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(m));
    return 1;
}
static int c_race_hairs(const FMECall *c, double *r) {
    return race_list(c, r, 0x8c);
}
static int c_race_eyes(const FMECall *c, double *r) {
    return race_list(c, r, 0xa8);
}
static int c_rank_female_names(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), f = a[0].u;
    if (!f || FORM_TYPE(f) != 8) return 1;
    for (uint32_t m = f + 0x3c; m; m = rds32(m + 4)) {
        uint32_t k = rds32(m);
        if (!k) continue;
        const char *t = gp(rds32(k + 8));
        push_str(id, t ? t : "");
    }
    return 1;
}
// GetActiveFactions / GetActiveRanks [actor]: the base form's factions that the actor's own changes do not mention,
// then the changed ones the actor is still in
static int active_factions(const FMECall *c, double *r, int ranks) {
    A(1) uint32_t id = new_array(c, r), actor = a[0].u ? a[0].u : c->this_obj;
    if (!actor || !is_ref(actor) || (FORM_TYPE(actor) != 59 && FORM_TYPE(actor) != 60)) return 1;
    uint32_t d = abd(rds32(actor + 0x20));
    if (!d) return 1;
    uint32_t t = 0x5e, x = fx->call_this(0x00410220u, actor + 0x44, 1, &t), changes = x ? rds32(x + 0xc) : 0;
    for (uint32_t m = d + 0x2c; m; m = rds32(m + 4)) {
        uint32_t e = rds32(m), fac = e ? rds32(e) : 0;
        if (!fac) continue;
        int changed = 0;
        for (uint32_t q = changes; q; q = rds32(q + 4)) {
            uint32_t xe = rds32(q);
            if (xe && rds32(xe) && FORM_ID(rds32(xe)) == FORM_ID(fac)) changed = 1;
        }
        if (!changed) {
            if (ranks)
                push_num(id, (int8_t)rds8(e + 4));
            else
                push_form(id, fac);
        }
    }
    for (uint32_t q = changes; q; q = rds32(q + 4)) {
        uint32_t xe = rds32(q);
        if (!xe || !rds32(xe) || (int8_t)rds8(xe + 4) < 0) continue;
        if (ranks)
            push_num(id, (int8_t)rds8(xe + 4));
        else
            push_form(id, rds32(xe));
    }
    return 1;
}
static int c_active_factions(const FMECall *c, double *r) {
    return active_factions(c, r, 0);
}
static int c_active_ranks(const FMECall *c, double *r) {
    return active_factions(c, r, 1);
}
// ---- more lists (behaviour from xNVSE's source, Commands_Misc.cpp; written here) ----
// An actor base's spells: TESSpellList, spells at +4 and leveled spells at +0xc. A leveled character (form type 0x2d)
// or creature (0x2c): TESLeveledList at +0x30, its entries at +4, each naming a form at +0. The game's default
// objects: 34 forms from +0x18 of the manager (pointer at 0x11ca80c).
static int spell_list(const FMECall *c, double *r, uint32_t off) {
    A(1) uint32_t id = new_array(c, r), f = base_of(c, a[0].u), sl = f ? fme_component(f, "TESSpellList") : 0;
    if (!sl) return 1;
    for (uint32_t m = sl + off; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(m));
    return 1;
}
static int c_base_spells(const FMECall *c, double *r) {
    return spell_list(c, r, 4);
}
static int c_base_levspells(const FMECall *c, double *r) {
    return spell_list(c, r, 0xc);
}
static int lev_refs(const FMECall *c, double *r, uint32_t type) {
    A(1) uint32_t id = new_array(c, r), f = base_of(c, a[0].u);
    if (!f || FORM_TYPE(f) != type) return 1;
    for (uint32_t m = f + 0x30 + 4; m; m = rds32(m + 4)) {
        uint32_t e = rds32(m);
        if (e) push_form(id, rds32(e));
    }
    return 1;
}
static int c_levchar_refs(const FMECall *c, double *r) {
    return lev_refs(c, r, 0x2d);
}
static int c_levcrea_refs(const FMECall *c, double *r) {
    return lev_refs(c, r, 0x2c);
}
static int c_default_forms(const FMECall *c, double *r) {
    uint32_t id = new_array(c, r), g = rds32(0x011ca80cu);
    if (!g) return 1;
    for (uint32_t i = 0; i < 34; i++)
        push_form(id, rds32(g + 0x18 + 4 * i));
    return 1;
}
static int c_nth_default_form(const FMECall *c, double *r) {
    A(1) uint32_t g = rds32(0x011ca80cu), i = a[0].u;
    if (g && i < 34) {
        uint32_t f = rds32(g + 0x18 + 4 * i), idv = f ? FORM_ID(f) : 0;
        *r = 0;
        memcpy(r, &idv, 4);
    }
    return 1;
}
static int c_set_nth_default_form(const FMECall *c, double *r) {
    A(2) uint32_t g = rds32(0x011ca80cu), i = a[0].u;
    if (g && i < 34) wrs32(g + 0x18 + 4 * i, a[1].u);
    return 1;
}
static int c_list_forms(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), l = a[0].u;
    if (!l || FORM_TYPE(l) != FT_FLST) return 1;
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(m));
    return 1;
}
static int c_head_parts(const FMECall *c, double *r) {
    A(1) uint32_t id = new_array(c, r), f = base_of(c, a[0].u);
    if (!f || FORM_TYPE(f) != 42) return 1;
    for (uint32_t m = f + 0x1dc; m; m = rds32(m + 4))
        if (rds32(m)) push_form(id, rds32(m));
    return 1;
}
static int c_rank_names(const FMECall *c,
                        double *r) {   // TESFaction ranks: {male name (BSString) +0, female name +8, insignia +0x10}
    A(1) uint32_t id = new_array(c, r), f = a[0].u;
    if (!f || FORM_TYPE(f) != FT_FACT) return 1;
    for (uint32_t m = f + 0x3c; m; m = rds32(m + 4)) {
        uint32_t rk = rds32(m);
        if (rk) {
            const char *s = gp(rds32(rk));
            push_str(id, s ? s : "");
        }
    }
    return 1;
}
static int c_pressed_keys(const FMECall *c, double *r) {
    (void)c;
    uint32_t id = new_array(c, r);
    for (int k = 1; k < 256; k++)
        if (rt_dinput_key_down(k)) push_num(id, k);
    return 1;
}
static int c_disabled_keys(const FMECall *c, double *r) {
    (void)c;
    uint32_t id = new_array(c, r);
    for (int k = 1; k < 264; k++)
        if (fnv_input_disabled(k)) push_num(id, k);
    return 1;
}

FMEExecute nvse_arrays_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"ar_Construct", c_ar_construct},
        {"ar_Null", c_ar_null},
        {"ar_DumpID", c_ar_dumpid},
        {"GetBaseFactions", c_base_factions},
        {"GetBaseRanks", c_base_ranks},
        {"GetBasePackages", c_base_packages},
        {"GetListForms", c_list_forms},
        {"GetBaseSpellListSpells", c_base_spells},
        {"GetBaseSpellListLevSpells", c_base_levspells},
        {"GetLevCharacterRefs", c_levchar_refs},
        {"GetLevCreatureRefs", c_levcrea_refs},
        {"GetDefaultForms", c_default_forms},
        {"GetNthDefaultForm", c_nth_default_form},
        {"SetNthDefaultForm", c_set_nth_default_form},
        {"GetRaceHairs", c_race_hairs},
        {"GetRaceEyes", c_race_eyes},
        {"GetFactionRankFemaleNames", c_rank_female_names},
        {"GetActiveFactions", c_active_factions},
        {"GetActiveRanks", c_active_ranks},
        {"GetHeadParts", c_head_parts},
        {"GetFactionRankNames", c_rank_names},
        {"GetPressedKeys", c_pressed_keys},
        {"GetDisabledKeys", c_disabled_keys},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
