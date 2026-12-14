// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible commands on the interface: menu tile values by path ("HUDMainMenu/child/trait"), the crosshair
// and console selections, and a few player queries. InterfaceManager at *0x011d8a80: menu root tile +0x9c, debug
// selection +0xf0, crosshair reference +0xfc. Tile::Value {id, tile, float, ...}. Game functions from the fnv_decomp.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
int fme_format(char *out, size_t n, const char *fmt, const FMEArg *args, int nargs);
static const FMEInterface *fx;

#define FNV_INTERFACE 0x011d8a80u
#define FNV_PLAYER 0x011dea3cu
#define FNV_TILE_CHILD 0x00a03da0u       // Tile::GetChildByName(name) (thiscall)
#define FNV_TILE_TRAIT 0x00a01860u       // Tile::TextToTrait(name) (cdecl)
#define FNV_TILE_VALUE 0x00a00f30u       // Tile::GetValue(trait) (thiscall)
#define FNV_TILE_GETCREATE 0x00a01000u   // Tile::GetOrCreateValue(trait) (thiscall)
#define FNV_VALUE_SETFLOAT                                                                                             \
    0x00a0a270u   // Tile::Value::SetFloat(float, clear actions) (thiscall); 0xa09410 is its refresh step
#define FNV_VALUE_SETSTRING 0x00a0a300u   // Tile::Value::SetString(text, bool) (thiscall)

#define FORM_ID(f) rds32((f) + 0xc)
static void ret_form(double *r, uint32_t form) {
    uint32_t id = form ? FORM_ID(form) : 0;
    *r = 0;
    memcpy(r, &id, 4);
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

// A tile by path: "Menu/child/child" (/ or \ between names). A name may carry ":n" for the n-th child of that name,
// and "*" stands for any child. Children: a list at tile +4 of {next, previous, tile}; a tile's name at +0x20.
//
// Two things make the walk necessary rather than a plain Tile::GetChildByName call:
//   * Tile::AddChild (0x00a0c9f0) PREPENDS to children.first (+0x04), so XML declaration order is children.last
//     (+0x08) walked back through node->prev (+0x04). "*:N" and "Name:N" both count in declaration order, which is
//     the order the menu's own scripts and NVSE's path lookup see.
//   * The wildcard "*:N" is 1-based in NVSE ("*:1" = the first child, "*:0" also the first), while a named
//     "Name:N" is 0-based ("MCM:0" = the first MCM, "MCM:1" = the second). MCM 1.5 uses both forms.
// Tile::GetChildByName is a pre-order search over children.first that also recurses into each child, so it is the
// right answer exactly when the name is unique in that subtree - the fast path below, kept for those names.
static uint32_t child_of(uint32_t tile, const char *part) {
    char name[128];
    snprintf(name, sizeof name, "%s", part);
    int idx = 0;
    char *colon = strchr(name, ':');
    if (colon) {
        *colon = 0;
        if (colon[1]) idx = atoi(colon + 1);
        if (idx < 0) idx = 0;
    }
    if (!colon && strcmp(name, "*")) {
        uint32_t g = gstrdup(name), t = fx->call_this(FNV_TILE_CHILD, tile, 1, &g);
        gfree(g);
        return t;
    }
    int any = !strcmp(name, "*");
    int want = (any && idx > 0) ? (idx - 1) : idx;
    uint32_t node = rds32(tile + 8);
    int use_prev = 1;
    if (!node) {   // no "last" recorded: fall back to first (+0x04) walked through next (+0x00)
        node = rds32(tile + 4);
        use_prev = 0;
    }
    for (uint32_t guard = 0; node && guard < 65536u; guard++) {
        uint32_t t = rds32(node + 8);
        uint32_t next = rds32(node + (use_prev ? 4u : 0u));
        uint32_t nm = t ? rds32(t + 0x20) : 0;
        if (t && (any || (nm && !strcasecmp((const char *)gp(nm), name)))) {
            if (want-- == 0) return t;
        }
        node = next;
    }
    return 0;
}
uint32_t fme_ui_tile(const char *path) {
    uint32_t im = rds32(FNV_INTERFACE), tile = im ? rds32(im + 0x9c) : 0;
    char buf[512];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *save = NULL, *p = strtok_r(buf, "/\\", &save); p && tile; p = strtok_r(NULL, "/\\", &save))
        tile = child_of(tile, p);
    return tile;
}
// "Menu/child/.../childcount": a virtual trait, not a value in the tile's value list. Tile::childCount sits at +0x0c
// (the same +0x0c the fnv_decomp's Tile layout has), and script_ext.c answers it the same way when Tile::GetValue
// finds nothing for the trait. MCM 1.5 calls GetUIFloat "StartMenu/.../childcount" directly, so the fallback is load
// bearing. Returns 1 when the final segment is "childcount" and its parent tile exists (out gets the count).
static int ui_childcount(const char *path, double *out) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s", path);
    char *last = strrchr(buf, '/'), *bs = strrchr(buf, '\\');
    if (bs > last) last = bs;
    if (!last || !last[1]) return 0;
    const char *trait = last + 1;
    if (strcasecmp(trait, "childcount")) return 0;
    *last = 0;
    uint32_t tile = fme_ui_tile(buf);
    if (!tile) return 0;
    *out = (double)rds32(tile + 0x0c);
    return 1;
}
// "Menu/child/.../trait" -> the tile value (created when make is set)
static uint32_t ui_value(const char *path, int make) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s", path);
    char *last = strrchr(buf, '/'), *bs = strrchr(buf, '\\');
    if (bs > last) last = bs;
    if (!last) return 0;
    *last++ = 0;
    uint32_t tile = fme_ui_tile(buf);
    if (!tile) return 0;
    uint32_t g = gstrdup(last), trait = fx->call(FNV_TILE_TRAIT, 1, &g);
    gfree(g);
    if (trait == 0x80000000u) return 0;
    return fx->call_this(make ? FNV_TILE_GETCREATE : FNV_TILE_VALUE, tile, 1, &trait);
}
int fme_ui_loaded(const char *path) {
    if (!fx) fx = fme_api();
    return fme_ui_tile(path) != 0;
}
const char *fme_ui_string(const char *path) {   // a tile value's text ("" when there is none)
    if (!fx) fx = fme_api();
    uint32_t v = ui_value(path, 0), p = v ? rds32(v + 0xc) : 0;
    return p ? (const char *)gp(p) : "";
}
// Tile::SetFloat (0x00a012d0) is Tile::GetOrCreateValue(trait) + AutoTileLock + Tile::Value::SetFloat(f, 1): the same
// create-then-set this does in two steps, minus the tile lock (a single-threaded UI walk here). Tile::Value::SetFloat
// alone on a value Tile::GetValue found would skip the create MCM 1.5 needs, so ui_value(path, 1) has to stay.
static void set_float(uint32_t v, float f) {
    uint32_t a[2];
    memcpy(&a[0], &f, 4);
    a[1] = 1;
    fx->call_this(FNV_VALUE_SETFLOAT, v, 2, a);
}
static int c_getuifloat(const FMECall *c, double *r) {
    A(1) uint32_t v = ui_value(a[0].s, 0);
    if (v) *r = rdsf(v + 8);
    else if (!ui_childcount(a[0].s, r)) *r = -999; /* -999: no such value, as scripts test for */
    if (fx->is_console()) fx->console_print("GetUIFloat >> %g", *r);
    return 1;
}
static int c_setuifloat(const FMECall *c, double *r) {
    A(2) uint32_t v = ui_value(a[0].s, 1);
    if (v) set_float(v, (float)num(&a[1]));
    return 1;
}
static int c_moduifloat(const FMECall *c, double *r) {
    A(2) uint32_t v = ui_value(a[0].s, 1);
    if (v) set_float(v, rdsf(v + 8) + (float)num(&a[1]));
    return 1;
}
static void set_string(uint32_t v, const char *s) {
    uint32_t g = gstrdup(s), a[2] = {g, 1};
    fx->call_this(FNV_VALUE_SETSTRING, v, 2, a);
    gfree(g);
}
static int c_setuistring(const FMECall *c, double *r) {
    A(2) uint32_t v = ui_value(a[0].s, 1);
    if (v) set_string(v, a[1].s);
    return 1;
}
// for other files (MCM's commands in fme_jip.c): a UI value that exists, read or set; 0 when there is no such value
int fme_ui_get_float(const char *path, double *out) {
    if (!fx) fx = fme_api();
    uint32_t v = ui_value(path, 0);
    if (v) {
        *out = rdsf(v + 8);
        return 1;
    }
    return ui_childcount(path, out);
}
// Put: GetOrCreateValue on a tile that exists and a trait name that is valid, as the Windows Tile::SetFloat /
// Tile::SetString do (MCM 1.5 writes traits its own menu XML never declared and reads them back, so creating them is
// what makes the menu work). 0 when the tile or the trait name is not there, the same as before.
int fme_ui_put_float(const char *path, float f) {
    if (!fx) fx = fme_api();
    uint32_t v = ui_value(path, 1);
    if (!v) return 0;
    set_float(v, f);
    return 1;
}
int fme_ui_put_string(const char *path, const char *t) {
    if (!fx) fx = fme_api();
    uint32_t v = ui_value(path, 1);
    if (!v) return 0;
    set_string(v, t);
    return 1;
}
static int c_setuistringex(const FMECall *c, double *r) {
    A(22) int given = 0;
    while (given < 22 && a[given].type != FME_PARAM_ABSENT)
        given++;
    char text[2048];
    fme_format(text, sizeof text, a[1].s, a + 2, given - 2);
    uint32_t v = ui_value(a[0].s, 1);
    if (v) set_string(v, text);
    return 1;
}

// a tile's value by trait name, or one of a tile below it by "child/trait" (0: there is none)
static uint32_t tile_value(uint32_t tile, const char *trait_name) {
    const char *slash = strrchr(trait_name, '/'), *bs = strrchr(trait_name, '\\');
    if (bs > slash) slash = bs;
    if (slash) {   // "child/.../trait": down the children first
        char buf[256];
        snprintf(buf, sizeof buf, "%.*s", (int)(slash - trait_name), trait_name);
        for (char *save = NULL, *p = strtok_r(buf, "/\\", &save); p && tile; p = strtok_r(NULL, "/\\", &save))
            tile = child_of(tile, p);
        if (!tile) return 0;
        trait_name = slash + 1;
    }
    uint32_t g = gstrdup(trait_name), trait = fx->call(FNV_TILE_TRAIT, 1, &g);
    gfree(g);
    return trait == 0x80000000u ? 0 : fx->call_this(FNV_TILE_VALUE, tile, 1, &trait);
}
// GetUIFloatInherited "Menu/child/.../trait" [leave the menu's own tile out]: for x, y and depth, the trait summed
// down the path (each tile on the way that has "locus" set adds its own); for systemcolor, the last one set on the
// way; any other trait as GetUIFloatAlt. -999 when the path leads nowhere.
static int c_getuifloatinherited(const FMECall *c, double *r) {
    A(2) *r = -999;
    char buf[512];
    snprintf(buf, sizeof buf, "%s", a[0].s);
    char *parts[32];
    int n = 0;
    for (char *save = NULL, *p = strtok_r(buf, "/\\", &save); p && n < 32; p = strtok_r(NULL, "/\\", &save))
        parts[n++] = p;
    uint32_t im = rds32(FNV_INTERFACE), root = im ? rds32(im + 0x9c) : 0,
             menu = root && n ? child_of(root, parts[0]) : 0;
    if (!menu || n < 2) return 1;
    const char *trait = parts[n - 1];
    int pos = !strcasecmp(trait, "x") || !strcasecmp(trait, "y") || !strcasecmp(trait, "depth");
    int color = !strcasecmp(trait, "systemcolor");
    if (!pos && !color) {
        uint32_t v = ui_value(a[0].s, 0);
        if (v) *r = rdsf(v + 8);
        else ui_childcount(a[0].s, r);   // ".../childcount" answers as it does for GetUIFloat
    } else {
        uint32_t tile = menu;
        float sum = 0;
        for (int i = 1; i < n - 1; i++) {
            if (!a[1].u || tile != menu) {
                uint32_t own = tile_value(tile, trait);
                if (pos) {
                    uint32_t locus = tile_value(tile, "locus");
                    if (locus && rdsf(locus + 8) != 0 && own) sum += rdsf(own + 8);
                } else if (own) {
                    sum = rdsf(own + 8);
                }
            }
            tile = child_of(tile, parts[i]);
            if (!tile) return 1;
        }
        uint32_t last = tile_value(tile, trait);
        if (last) sum = pos ? sum + rdsf(last + 8) : rdsf(last + 8);
        *r = sum;
    }
    if (fx->is_console()) fx->console_print("GetUIFloatInherited >> %.4f", *r);
    return 1;
}
// SortUIListBox "path of the list" "keys[$destination[$increment]]": the list's entries put in order by moving them.
// keys: trait names separated by commas, each with optional marks in this order: "-" backwards, "#" a text value read
// as a number, "@" an item's name without its count "(5)" and its "+". An entry counts when its "listindex" is 0 or
// more and it has every key trait. In the new order each entry's destination trait (default "_y") is set to the sum
// of the increment traits (default "height") of the entries before it.
enum { SORT_BACKWARDS = 1, SORT_ITEM_NAME = 2, SORT_AS_NUMBER = 4, SORT_KEYS = 8 };
typedef struct {
    uint32_t tile;
    int order;   // where it was: entries that compare equal keep their order
    struct {
        int is_number;
        float n;
        char s[160];
    } v[SORT_KEYS];
} SortEntry;
static int sort_nkeys, sort_flags[SORT_KEYS];
static int sort_compare(const void *pa, const void *pb) {
    const SortEntry *x = pa, *y = pb;
    for (int k = 0; k < sort_nkeys; k++) {
        if (x->v[k].is_number != y->v[k].is_number) break;   // NVSE: not before one another
        float cmp = x->v[k].is_number ? x->v[k].n - y->v[k].n : (float)strcmp(x->v[k].s, y->v[k].s);
        if (sort_flags[k] & SORT_BACKWARDS) cmp = -cmp;
        if (cmp < 0) return -1;
        if (cmp > 0) return 1;
    }
    return x->order - y->order;
}
static void item_name_only(char *s) {
    size_t l = strlen(s);
    if (l > 1 && s[l - 1] == ')') {   // "9mm Pistol (5)" -> "9mm Pistol"
        size_t i = l - 1;
        int digits = 0;
        while (i > 0 && s[i - 1] >= '0' && s[i - 1] <= '9') {
            i--;
            digits++;
        }
        if (digits && i > 0 && s[i - 1] == '(') {
            i--;
            while (i > 0 && s[i - 1] == ' ')
                i--;
            s[i] = 0;
        }
    }
    l = strlen(s);
    if (l > 1 && s[l - 1] == '+') s[l - 1] = 0;
}
static int c_sortuilistbox(const FMECall *c, double *r) {
    A(2) char spec[512], *keys = spec, *dest = "_y", *step = "height";
    snprintf(spec, sizeof spec, "%s", a[1].s);
    char *dollar = strchr(spec, '$');
    if (dollar) {
        *dollar = 0;
        if (dollar[1]) dest = dollar + 1;
        char *second = strchr(dollar + 1, '$');
        if (second) {
            *second = 0;
            if (second[1]) step = second + 1;
        }
    }
    char *names[SORT_KEYS];
    sort_nkeys = 0;
    for (char *save = NULL, *k = strtok_r(keys, ",", &save); k && sort_nkeys < SORT_KEYS;
         k = strtok_r(NULL, ",", &save)) {
        int f = 0;
        if (*k == '-') f |= SORT_BACKWARDS, k++;
        if (*k == '#') f |= SORT_AS_NUMBER, k++;
        if (*k == '@') f |= SORT_ITEM_NAME, k++;
        sort_flags[sort_nkeys] = f;
        names[sort_nkeys++] = k;
    }
    uint32_t list = fme_ui_tile(a[0].s);
    if (!list) return 1;
    SortEntry *e = NULL;
    int n = 0, cap = 0;
    for (uint32_t node = rds32(list + 4); node; node = rds32(node)) {
        uint32_t tile = rds32(node + 8), index = tile ? tile_value(tile, "listindex") : 0;
        if (!index || rdsf(index + 8) < 0) continue;
        if (n == cap) e = realloc(e, sizeof *e * (size_t)(cap = cap ? cap * 2 : 64));
        SortEntry *x = &e[n];
        memset(x, 0, sizeof *x);
        x->tile = tile;
        x->order = n;
        int has_all = 1;
        for (int k = 0; k < sort_nkeys && has_all; k++) {
            uint32_t v = tile_value(tile, names[k]), text = v ? rds32(v + 0xc) : 0;
            if (!v) {
                has_all = 0;   // a scroll bar and the like
            } else if (text && !(sort_flags[k] & SORT_AS_NUMBER)) {
                snprintf(x->v[k].s, sizeof x->v[k].s, "%s", (const char *)gp(text));
                if (sort_flags[k] & SORT_ITEM_NAME) item_name_only(x->v[k].s);
            } else {
                x->v[k].is_number = 1;
                x->v[k].n = text ? (float)atof((const char *)gp(text)) : rdsf(v + 8);
            }
        }
        if (has_all) n++;
    }
    if (n) qsort(e, (size_t)n, sizeof *e, sort_compare);
    float at = 0;
    for (int i = 0; i < n; i++) {
        uint32_t inc = tile_value(e[i].tile, step), to = inc ? tile_value(e[i].tile, dest) : 0;
        if (!to) continue;
        set_float(to, at);
        at += rdsf(inc + 8);
    }
    free(e);
    return 1;
}

static int c_crosshair(const FMECall *c, double *r) {
    (void)c;
    uint32_t im = rds32(FNV_INTERFACE);
    ret_form(r, im ? rds32(im + 0xfc) : 0);
    if (fx->is_console())
        fx->console_print("GetCrosshairRef >> %08X", im && rds32(im + 0xfc) ? FORM_ID(rds32(im + 0xfc)) : 0);
    return 1;
}
static int c_debugsel(const FMECall *c, double *r) {
    (void)c;
    uint32_t im = rds32(FNV_INTERFACE);
    ret_form(r, im ? rds32(im + 0xf0) : 0);
    return 1;
}
static int c_swimming(const FMECall *c, double *r) {
    (void)c;
    uint32_t p = rds32(FNV_PLAYER);
    *r = p ? rds8(p + 0x14d) != 0 : 0;
    return 1;
}
static int c_pickoneof(const FMECall *c, double *r) {   // a random form from a form list
    A(1) uint32_t l = a[0].u;
    if (!l) return 1;
    int n = 0;
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m)) n++;
    if (!n) return 1;
    int k = (int)(arc4random_uniform((uint32_t)n));
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m) && k-- == 0) {
            ret_form(r, rds32(m));
            break;
        }
    return 1;
}

FMEExecute nvse_ui_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"GetUIFloat", c_getuifloat},
        {"SetUIFloat", c_setuifloat},
        {"ModUIFloat", c_moduifloat},
        {"SetUIString", c_setuistring},
        {"SetUIStringEx", c_setuistringex},
        {"GetUIFloatAlt", c_getuifloat},
        {"GetUIFloatInherited", c_getuifloatinherited},
        {"SortUIListBox", c_sortuilistbox},
        {"SetUIFloatAlt", c_setuifloat},
        {"SetUIStringAlt", c_setuistringex},
        {"GetCrosshairRef", c_crosshair},
        {"GetDebugSelection", c_debugsel},
        {"IsPlayerSwimming", c_swimming},
        {"PickOneOf", c_pickoneof},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
