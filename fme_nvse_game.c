// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible commands on game state: settings, form flags and IDs, mods, references, scripts, save loads.
// Game functions and layouts from the fnv_decomp (addresses in comments).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <strings.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_FLAGS(f) rds32((f) + 8)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_REFR = 58, FT_LAST_REF = 64 };
static int is_ref(uint32_t f) {
    return f && FORM_TYPE(f) >= FT_REFR && FORM_TYPE(f) <= FT_LAST_REF;
}
static void ret_form(double *r, uint32_t form) {
    uint32_t id = form ? FORM_ID(form) : 0;
    *r = 0;
    memcpy(r, &id, 4);
}
static double num(const FMEArg *a) {
    return a->type == FME_PARAM_FLOAT ? a->f : (double)(int32_t)a->u;
}
static int ARGN(const FMECall *c, FMEArg *a) {
    int n = nvse_param_count(c->opcode);
    if (n > 8) n = 8;
    memset(a, 0, sizeof *a * 8);
    return !n || fx->extract_args(c, a, n);
}
#define ARGS                                                                                                           \
    FMEArg a[8];                                                                                                       \
    *r = 0;                                                                                                            \
    if (!ARGN(c, a)) return 1
static void echo(const char *name, double v) {
    if (fx->is_console()) fx->console_print("%s >> %g", name, v);
}
static uint32_t ref_or_self(const FMECall *c, const FMEArg *a) {
    return a->u ? a->u : c->this_obj;
}

// ---- game and INI settings: Setting {vtable, value, name} ----
#define FNV_GMST_COLLECTION 0x00404a70u   // GameSettingCollection::GetSingleton (cdecl)
#define FNV_GMST_GETPTR 0x004f8a30u       // SettingCollectionMap::GetPtr(name) (thiscall)
#define FNV_INI_COLLECTION 0x0044f560u    // INISettingCollection (cdecl)
#define FNV_INIPREF_COLL 0x004de490u      // INIPrefSettingCollection (cdecl)
#define FNV_INI_GETPTR 0x005e02b0u        // SettingCollectionList::GetPtr(name) (thiscall)
uint32_t fme_find_setting(const char *name, int ini);
static uint32_t find_setting(const char *name, int ini) {
    return fme_find_setting(name, ini);
}
uint32_t fme_find_setting(const char *name, int ini) {
    uint32_t s = 0, g = gstrdup(name);
    if (!ini) {
        uint32_t coll = fx->call(FNV_GMST_COLLECTION, 0, NULL);
        if (coll) s = fx->call_this(FNV_GMST_GETPTR, coll, 1, &g);
    } else {
        uint32_t coll = fx->call(FNV_INI_COLLECTION, 0, NULL);
        if (coll) s = fx->call_this(FNV_INI_GETPTR, coll, 1, &g);
        if (!s && (coll = fx->call(FNV_INIPREF_COLL, 0, NULL))) s = fx->call_this(FNV_INI_GETPTR, coll, 1, &g);
        if (!s && (coll = fx->call(0x0045d180u, 0, NULL)))
            s = fx->call_this(FNV_INI_GETPTR, coll, 1,
                              &g);   // the renderer's settings (iSize W:Display and the rest of the display ones)
    }
    gfree(g);
    return s;
}
static char setting_kind(uint32_t s) {
    const char *n = gp(rds32(s + 8));
    return n ? (char)(*n | 0x20) : 0;
}   // f i u b s
static int get_setting(const FMECall *c, double *r, int ini) {
    ARGS;
    uint32_t s = find_setting(a[0].s, ini);
    if (!s) return 1;
    switch (setting_kind(s)) {
    case 'f': *r = rdsf(s + 4); break;
    case 'i': *r = (int32_t)rds32(s + 4); break;
    case 'u': *r = rds32(s + 4); break;
    case 'b': *r = rds8(s + 4) != 0; break;
    default: return 1;
    }
    echo(a[0].s, *r);
    return 1;
}
static int set_setting(const FMECall *c, double *r, int ini) {
    ARGS;
    uint32_t s = find_setting(a[0].s, ini);
    if (!s) return 1;
    double v = num(&a[1]);
    switch (setting_kind(s)) {
    case 'f': wrsf(s + 4, (float)v); break;
    case 'i':
    case 'u': wrs32(s + 4, (uint32_t)(int64_t)v); break;
    case 'b': wrs8(s + 4, v != 0); break;
    default: return 1;
    }
    *r = 1;
    return 1;
}
static int c_getgmst(const FMECall *c, double *r) {
    return get_setting(c, r, 0);
}
static int c_setgmst(const FMECall *c, double *r) {
    return set_setting(c, r, 0);
}
static int c_getini(const FMECall *c, double *r) {
    return get_setting(c, r, 1);
}
static int c_setini(const FMECall *c, double *r) {
    return set_setting(c, r, 1);
}

// ---- form flags and IDs ----
#define FLAG_QUEST_ITEM 0x400u      // TESForm flags: quest item (base forms), persistent (references)
#define FNV_SET_QUEST 0x00484860u   // TESForm::SetQuestObject(bool) (thiscall)
static uint32_t form_arg(const FMECall *c, const FMEArg *a) {
    uint32_t f = a->u ? a->u : c->this_obj;
    return f;
}
static int c_isquestitem(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    if (is_ref(f) && !a[0].u) f = rds32(f + 0x20);
    *r = f && (FORM_FLAGS(f) & FLAG_QUEST_ITEM);
    echo("IsQuestItem", *r);
    return 1;
}
static int c_setquestitem(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = a[1].u ? a[1].u : (is_ref(c->this_obj) ? rds32(c->this_obj + 0x20) : 0);
    if (f) {
        uint32_t v = num(&a[0]) != 0;
        fx->call_this(FNV_SET_QUEST, f, 1, &v);
    }
    return 1;
}
static int c_ispersistent(const FMECall *c, double *r) {
    (void)r;
    *r = is_ref(c->this_obj) && (FORM_FLAGS(c->this_obj) & FLAG_QUEST_ITEM);
    echo("IsPersistent", *r);
    return 1;
}
static int c_getflagslow(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    *r = f ? (FORM_FLAGS(f) & 0xffff) : 0;
    return 1;
}
static int c_getflagshigh(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    *r = f ? (FORM_FLAGS(f) >> 16) : 0;
    return 1;
}
static int c_setflagslow(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = a[1].u ? a[1].u : c->this_obj;
    if (f) wrs32(f + 8, (FORM_FLAGS(f) & 0xffff0000u) | ((uint32_t)(int64_t)num(&a[0]) & 0xffff));
    return 1;
}
static int c_setflagshigh(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = a[1].u ? a[1].u : c->this_obj;
    if (f) wrs32(f + 8, (FORM_FLAGS(f) & 0xffffu) | ((uint32_t)(int64_t)num(&a[0]) << 16));
    return 1;
}
static int c_iscloned(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    *r = f && (FORM_ID(f) >> 24) == 0xff;
    return 1;
}
static int c_sourcemodindex(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    *r = f ? (FORM_ID(f) >> 24) : -1;
    echo("GetSourceModIndex", *r);
    return 1;
}
static int c_localrefindex(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = form_arg(c, &a[0]);
    *r = f ? (FORM_ID(f) & 0xffffff) : 0;
    return 1;
}
static int c_buildref(const FMECall *c, double *r) {
    ARGS;
    uint32_t id = ((uint32_t)(int64_t)num(&a[0]) << 24) | ((uint32_t)(int64_t)num(&a[1]) & 0xffffff);
    ret_form(r, fx->lookup_form(id));
    return 1;
}

// ---- mods: TESDataHandler (0x011c3f2c) pFileIndex[255] at +0x21c, its count at +0x218; TESFile name at +0x20 ----
#define FNV_DATA_HANDLER 0x011c3f2cu
static uint32_t dh(void) {
    return rds32(FNV_DATA_HANDLER);
}
static int nmods(void) {
    uint32_t d = dh();
    return d ? (int)rds32(d + 0x218) : 0;
}
static uint32_t mod_file(int i) {
    uint32_t d = dh();
    return d && i >= 0 && i < nmods() && i < 255 ? rds32(d + 0x21c + 4u * (uint32_t)i) : 0;
}
static int mod_index(const char *name) {
    for (int i = 0; i < nmods(); i++) {
        uint32_t f = mod_file(i);
        if (f && !strcasecmp((const char *)gp(f + 0x20), name)) return i;
    }
    return -1;
}
static int c_nummods(const FMECall *c, double *r) {
    (void)c;
    *r = nmods();
    echo("GetNumLoadedMods", *r);
    return 1;
}
static int c_modindex(const FMECall *c, double *r) {
    ARGS;
    *r = mod_index(a[0].s);
    if (*r < 0) *r = 255;
    echo("GetModIndex", *r);
    return 1;
}
static int c_ismodloaded(const FMECall *c, double *r) {
    ARGS;
    *r = mod_index(a[0].s) >= 0;
    echo("IsModLoaded", *r);
    return 1;
}

// ---- references ----
#define FNV_REF_WORLDSPACE 0x00575d70u   // TESObjectREFR::GetWorldSpace (thiscall)
#define FNV_REF_OWNER 0x00567790u        // TESObjectREFR::GetOwner (thiscall)
#define FNV_EXTRA_GET 0x00410220u        // BaseExtraList::GetExtraData(type) (thiscall)
#define XD_COUNT 0x24
static uint32_t extra(uint32_t ref, uint32_t type) {
    return is_ref(ref) ? fx->call_this(FNV_EXTRA_GET, ref + 0x44, 1, &type) : 0;
}
static int c_parentcell(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = ref_or_self(c, &a[0]);
    ret_form(r, is_ref(f) ? rds32(f + 0x40) : 0);
    return 1;
}
static int c_parentworld(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = ref_or_self(c, &a[0]);
    ret_form(r, is_ref(f) ? fx->call_this(FNV_REF_WORLDSPACE, f, 0, NULL) : 0);
    return 1;
}
uint32_t fme_component(uint32_t form, const char *cls);   // fme_nvse_forms.c
extern int fme_args_any_form;
// ---- ownership, required rank, keys (behaviour from xNVSE's source, Commands_MiscRef.cpp; written here) ----
// Extra data read straight from the list: ExtraOwnership (0x21) owner +0xc, ExtraRank (0x23) rank +0xc, ExtraLock
// (0x2a) data +0xc with its key +4, ExtraFactionChanges (0x5e) a list of {faction, rank} through +0xc. A reference's
// list is at +0x44, a cell's at +0x28. GetOwner is the reference's own owner only (the game's own
// GetOwner falls back to the cell's; NVSE's does not).
static uint32_t xlist_get(uint32_t list, uint32_t type) {
    return list ? fx->call_this(FNV_EXTRA_GET, list, 1, &type) : 0;
}
static uint32_t xlist_owner(uint32_t list) {
    uint32_t x = xlist_get(list, 0x21);
    return x ? rds32(x + 0xc) : 0;
}
static uint32_t xlist_rank(uint32_t list) {
    uint32_t x = xlist_get(list, 0x23);
    return x ? rds32(x + 0xc) : 0;
}
static uint32_t new_extra(uint8_t type, uint32_t size, uint32_t vtbl) {
    uint32_t x = fx->alloc(size);
    if (!x) return 0;
    memset(fx->g2h(x), 0, size);
    wrs32(x, vtbl);
    wrs8(x + 4, type);
    return x;
}
static int c_getowner(const FMECall *c, double *r) {
    *r = 0;
    if (c->this_obj) ret_form(r, xlist_owner(c->this_obj + 0x44));
    return 1;
}
static int c_parentcellowner(const FMECall *c, double *r) {
    *r = 0;
    uint32_t cell = c->this_obj ? rds32(c->this_obj + 0x40) : 0;
    if (cell) ret_form(r, xlist_owner(cell + 0x28));
    return 1;
}
static int c_ownerrank(const FMECall *c, double *r) {
    *r = c->this_obj ? xlist_rank(c->this_obj + 0x44) : 0;
    return 1;
}
static int c_parentcellownerrank(const FMECall *c, double *r) {
    uint32_t cell = c->this_obj ? rds32(c->this_obj + 0x40) : 0;
    *r = cell ? xlist_rank(cell + 0x28) : 0;
    return 1;
}
// SetOwningFactionRequiredRank rank: a nonzero rank is added to the reference as a new ExtraRank; returns the rank
static int c_setownerrank(const FMECall *c, double *r) {
    ARGS;
    if (!c->this_obj) return 1;
    uint32_t rank = a[0].u;
    if (rank) {
        uint32_t x = new_extra(0x23, 0x10, 0x010158ccu);
        if (x) {
            wrs32(x + 0xc, rank);
            fx->call_this(0x0040ff60u, c->this_obj + 0x44, 1, &x);
        }
    }
    *r = rank;
    return 1;
}
// an actor's rank in a faction: the reference's own faction changes first, else its base's faction list; -1 for none
int fme_actor_faction_rank(uint32_t ref, uint32_t faction) {
    uint32_t x = xlist_get(ref + 0x44, 0x5e), l = x ? rds32(x + 0xc) : 0;
    for (uint32_t n = l; n; n = rds32(n + 4)) {
        uint32_t d = rds32(n);
        if (d && rds32(d) == faction) return (int8_t)rds8(d + 4);
    }
    uint32_t base = rds32(ref + 0x20), ab = base ? fme_component(base, "TESActorBaseData") : 0;
    if (!ab) return -1;
    for (uint32_t n = ab + 0x2c; n; n = rds32(n + 4)) {
        uint32_t d = rds32(n);
        if (d && rds32(d) == faction) return (int8_t)rds8(d + 4);
    }
    return -1;
}
// whether "who" owns "thing": the thing's own owner and rank, else its cell's; an NPC owner must be who's base form,
// a faction owner needs who's rank in it to reach the required rank
static double owns(uint32_t who, uint32_t thing) {
    uint32_t owner = xlist_owner(thing + 0x44), cell = rds32(thing + 0x40);
    int rank = 0;
    if (!owner) {
        owner = cell ? xlist_owner(cell + 0x28) : 0;
        if (owner) rank = (int8_t)xlist_rank(cell + 0x28);
    } else
        rank = (int8_t)xlist_rank(thing + 0x44);
    if (!owner) return 0;
    if (FORM_ID(owner) == FORM_ID(rds32(who + 0x20))) return 1;
    return FORM_TYPE(owner) == 8 && fme_actor_faction_rank(who, owner) >= rank ? 1 : 0;
}
// HasOwnership ref: the calling actor owns the reference. IsOwned actor: the calling reference is owned by the actor.
static int c_hasownership(const FMECall *c, double *r) {
    ARGS;
    if (c->this_obj && a[0].u) *r = owns(c->this_obj, a[0].u);
    if (fx->is_console()) fx->console_print("HasOwnership >> %.2f", *r);
    return 1;
}
static int c_isowned(const FMECall *c, double *r) {
    ARGS;
    if (c->this_obj && a[0].u) *r = owns(a[0].u, c->this_obj);
    if (fx->is_console()) fx->console_print("IsOwned >> %.2f", *r);
    return 1;
}
// GetOpenKey / SetOpenKey key / ClearOpenKey: the key of the calling reference's lock. Set makes a lock record when
// there is none (unlocked, level 0); Clear removes the whole lock record.
static int c_getopenkey(const FMECall *c, double *r) {
    *r = 0;
    uint32_t x = c->this_obj ? xlist_get(c->this_obj + 0x44, 0x2a) : 0, d = x ? rds32(x + 0xc) : 0;
    if (d) ret_form(r, rds32(d + 4));
    return 1;
}
static int c_setopenkey(const FMECall *c, double *r) {
    *r = 0;
    if (!c->this_obj) return 1;
    FMEArg a[1];
    memset(a, 0, sizeof a);
    {
        extern int fme_args_any_form;
        fme_args_any_form = 1;
    }
    fx->extract_args(c, a, 1);
    uint32_t key = a[0].u;
    if (!key || FORM_TYPE(key) != 0x2e) return 1;
    uint32_t x = xlist_get(c->this_obj + 0x44, 0x2a);
    if (!x) {
        x = new_extra(0x2a, 0x10, 0x0101589cu);
        uint32_t d = x ? fx->alloc(0x14) : 0;
        if (!d) return 1;
        memset(fx->g2h(d), 0, 0x14);
        wrs32(x + 0xc, d);
        fx->call_this(0x0040ff60u, c->this_obj + 0x44, 1, &x);
    }
    uint32_t d = rds32(x + 0xc);
    if (!d) return 1;
    wrs32(d + 4, key);
    *r = 1;
    return 1;
}
static int c_clearopenkey(const FMECall *c, double *r) {
    *r = 0;
    uint32_t x = c->this_obj ? xlist_get(c->this_obj + 0x44, 0x2a) : 0;
    if (!x) return 1;
    uint32_t ra[2] = {x, 1};
    fx->call_this(0x00410020u, c->this_obj + 0x44, 2, ra);
    *r = 1;
    return 1;
}
// GetTFC: whether the free camera (the tfc console command) is on: the byte at +6 of the game's OS globals
static int c_gettfc(const FMECall *c, double *r) {
    (void)c;
    uint32_t g = rds32(0x011dea0cu);
    *r = g ? rds8(g + 6) : 0;
    if (fx->is_console()) fx->console_print("GetTFC: %f", *r);
    return 1;
}
// GetHeadingAngleX target: how far the calling reference would have to tilt (degrees) to face the target's height
static int c_headinganglex(const FMECall *c, double *r) {
    ARGS;
    uint32_t me = c->this_obj, t = a[0].u;
    if (!me || !t) return 1;
    float dx = rdsf(me + 0x30) - rdsf(t + 0x30), dy = rdsf(me + 0x34) - rdsf(t + 0x34),
          dz = rdsf(me + 0x38) - rdsf(t + 0x38);
    float hyp = sqrtf(dx * dx + dy * dy + dz * dz);
    *r = (asin((double)(dz / hyp)) - (double)rdsf(me + 0x24)) * 57.29577951308232;
    return 1;
}
int fme_invref_count(uint32_t ref);
static int c_getrefcount(const FMECall *c, double *r) {
    ARGS;
    uint32_t x = extra(ref_or_self(c, &a[0]), XD_COUNT);
    *r = x ? (int16_t)rds16(x + 0xc) : 1;
    {
        int k = fme_invref_count(ref_or_self(c, &a[0]));
        if (k >= 0) *r = k;
    }
    echo("GetRefCount", *r);
    return 1;
}
static int c_setrefcount(const FMECall *c, double *r) {
    ARGS;
    uint32_t x = extra(c->this_obj, XD_COUNT);
    if (x) wrs16(x + 0xc, (uint16_t)(int)num(&a[0]));
    return 1;
}

// ---- scripts on forms: TESScriptableForm {vtable, Script*, ...} through RTTI ----
uint32_t fme_component(uint32_t form, const char *cls);   // fme_nvse_forms.c
static uint32_t scriptable(uint32_t f) {
    if (is_ref(f)) f = rds32(f + 0x20);
    return f ? fme_component(f, "TESScriptableForm") : 0;
}
static int c_isscripted(const FMECall *c, double *r) {
    ARGS;
    uint32_t s = scriptable(form_arg(c, &a[0]));
    *r = s && rds32(s + 4);
    echo("IsScripted", *r);
    return 1;
}
static int c_getscript(const FMECall *c, double *r) {
    ARGS;
    uint32_t s = scriptable(form_arg(c, &a[0]));
    ret_form(r, s ? rds32(s + 4) : 0);
    return 1;
}
static int c_removescript(const FMECall *c, double *r) {
    ARGS;
    uint32_t s = scriptable(form_arg(c, &a[0]));
    if (s) {
        ret_form(r, rds32(s + 4));
        wrs32(s + 4, 0);
    }
    return 1;
}
static int c_setscript(const FMECall *c, double *r) {
    ARGS;
    uint32_t s = scriptable(a[1].u ? a[1].u : c->this_obj);
    if (s && a[0].u) {
        ret_form(r, rds32(s + 4));
        wrs32(s + 4, a[0].u);
    }
    return 1;
}

// ---- save loads: GetGameLoaded is true once per script after each load; GetGameRestarted once per script per run ----
int fme_c_label(const FMECall *, double *);
int fme_c_goto(const FMECall *, double *);
static unsigned load_epoch = 0;
void fme_on_load_game(CPU *c) {
    void fme_cosave_on_load(CPU *);
    void fme_pc_reset(void);
    load_epoch++;
    fme_pc_reset();   // NVSE's per-mod player controls start over (fme_nvse_controls.c)
    void fme_knvse_on_load(void);
    fme_knvse_on_load();   // kNVSE's per-actor animation state (fme_knvse.c)
    {
        void fme_nosave_reset(void);
        fme_nosave_reset();   // ToggleDisableSaves too (fme_jip.c)
    }
    {
        void fme_events_on_load(void);
        fme_events_on_load();   // the handlers SetEventHandlerAlt set are gone (fme_expr.c)
    }
    fme_cosave_on_load(c);
    {   // NVSE's events for a load (fme_expr.c); the save's name is the first argument
        void fme_event_save_name(CPU *, const char *, const char *);
        void fme_event_loaded(void);
        uint32_t p = rds32(c->esp + 4);
        if (p >= 0x10000) {
            char name[260];
            snprintf(name, sizeof name, "%s", (const char *)gp(p));
            fme_event_save_name(c, "preloadgame", name);
            fme_event_save_name(c, "loadgame", name);
        }
        fme_event_loaded();
    }
}   // hooks.txt: BGSSaveLoadGame::LoadGame(name, ...)
#define NSEEN 4096
static struct {
    uint32_t script;
    unsigned epoch;
    uint8_t restarted;
} seen[NSEEN];
static int slot(uint32_t script) {
    unsigned h = (script >> 4) % NSEEN;
    for (unsigned i = 0; i < NSEEN; i++) {
        unsigned k = (h + i) % NSEEN;
        if (seen[k].script == script || !seen[k].script) {
            seen[k].script = script;
            return (int)k;
        }
    }
    return -1;
}
static int c_gameloaded(const FMECall *c, double *r) {
    int k = slot(c->script);
    *r = 0;
    if (k >= 0 && seen[k].epoch != load_epoch) {
        seen[k].epoch = load_epoch;
        *r = load_epoch > 0;
    }
    return 1;
}
static int c_gamerestarted(const FMECall *c, double *r) {
    int k = slot(c->script);
    *r = 0;
    if (k >= 0 && !seen[k].restarted) {
        seen[k].restarted = 1;
        *r = 1;
    }
    return 1;
}

// ---- console echo (the exe's TLS flag) ----
int fme_console_echo(int set, int value);   // fme.c
static int c_getconsoleecho(const FMECall *c, double *r) {
    (void)c;
    *r = fme_console_echo(0, 0);
    return 1;
}
static int c_setconsoleecho(const FMECall *c, double *r) {
    ARGS;
    fme_console_echo(1, num(&a[0]) != 0);
    return 1;
}

// ---- walking the references of cells: GetFirstRef / GetNextRef, GetNumRefs, GetRefs, GetInGrid and their ...InCell
// forms (behaviour from xNVSE's source, Commands_MiscRef.cpp; written here) ----
// type: 0 any reference, 200 actors (NPCs and creatures, never the player), 201 things that can be carried, else a
// base form type (the player's base never matches). depth: 0 the cell alone; n the cells within n around it in an
// exterior, row by row from the lowest x and y; -1 uGridsToLoad itself as the depth. Unless taken ones are asked for,
// a reference that was picked up or deleted (flags 0x22) is skipped (actors are not checked for that).
// The counting and listing forms add: within a distance of the calling reference, within an angle of where it faces,
// and with a given base form. Cell: coordinates through +0x48, references +0xac, worldspace +0xc0; a worldspace's
// cells are a map at +0x30 keyed (x << 16) + (y & 0xffff).
#include <math.h>
#include "fme_arrays.h"
typedef struct {
    uint32_t cell, cur, world, node;
    int8_t x, y;
    uint8_t depth;
    int started;
} CellWalk;
static uint32_t world_cell(uint32_t world, int x, int y) {
    uint32_t map = rds32(world + 0x30), key = ((uint32_t)x << 16) + (uint32_t)(((int32_t)((uint32_t)y << 16)) >> 16);
    if (!map) return 0;
    uint32_t nb = rds32(map + 4), bk = rds32(map + 8);
    if (!nb || !bk) return 0;
    int g = 0;
    for (uint32_t e = rds32(bk + 4 * (key % nb)); e && g < 100000; e = rds32(e), g++)
        if (rds32(e + 4) == key) return rds32(e + 8);
    return 0;
}
static int cell_xy(uint32_t cell, int *x, int *y) {
    uint32_t cd = rds32(cell + 0x48);
    *x = cd ? (int32_t)rds32(cd) : 0;
    *y = cd ? (int32_t)rds32(cd + 4) : 0;
    return cd != 0;
}
static int walk_next_cell(CellWalk *w) {
    if (!w->world || !w->depth) {
        w->cur = 0;
        return 0;
    }
    int cx, cy;
    cell_xy(w->cell, &cx, &cy);
    do {
        if (w->x - cx == w->depth) {
            if (w->y - cy == w->depth) {
                w->cur = 0;
                return 0;
            }
            w->y++;
            w->x = (int8_t)(w->x - w->depth * 2);
        } else
            w->x++;
        w->cur = world_cell(w->world, w->x, w->y);
    } while (!w->cur);
    return 1;
}
static void walk_start(CellWalk *w, uint32_t cell, int depth) {
    memset(w, 0, sizeof *w);
    w->cell = cell;
    w->world = rds32(cell + 0xc0);
    int cx, cy;
    cell_xy(cell, &cx, &cy);
    if (w->world && depth) {
        w->depth = (uint8_t)depth;
        w->x = (int8_t)(cx - w->depth);
        w->y = (int8_t)(cy - w->depth);
        w->cur = world_cell(w->world, w->x, w->y);
    } else {
        w->cur = cell;
        w->x = (int8_t)cx;
        w->y = (int8_t)cy;
    }
    if (!w->cur) walk_next_cell(w);
}
typedef struct {
    uint32_t type, the_ref, from, base;
    int taken;
    float max_dist, max_angle;
} RefWant;
static int carried_type(uint32_t base) {
    switch (FORM_TYPE(base)) {
    case 0x18:
    case 0x19:
    case 0x1a:
    case 0x1d:
    case 0x1f:
    case 0x28:
    case 0x29:
    case 0x2e:
    case 0x2f:
    case 0x31:
    case 0x60:
    case 0x67:
    case 0x6c:
    case 0x73:
    case 0x74: return 1;
    case 0x1e: return (rds32(base + 0xa8) & 2) != 0;   // a light that can be carried
    default: return 0;
    }
}
static int ref_wanted(const RefWant *q, uint32_t ref) {
    uint32_t base = rds32(ref + 0x20);
    if (!base) return 0;
    int taken_ok = q->taken || !(FORM_FLAGS(ref) & 0x22);
    if (q->type == 202) return ref == q->the_ref;
    if (q->type != 200 && !taken_ok) return 0;
    if (q->base && base != q->base) return 0;
    if (q->type == 200) {
        uint32_t t = FORM_TYPE(base);
        if (t != 0x2b && (t != 0x2a || FORM_ID(base) == 7)) return 0;
    } else if (q->type == 201) {
        if (!carried_type(base)) return 0;
    } else if (q->type != 0) {
        if (FORM_TYPE(base) != q->type || FORM_ID(base) == 7) return 0;
    }
    if (q->from && ref != q->from) {
        float dx = rdsf(ref + 0x30) - rdsf(q->from + 0x30), dy = rdsf(ref + 0x34) - rdsf(q->from + 0x34),
              dz = rdsf(ref + 0x38) - rdsf(q->from + 0x38);
        if (q->max_dist > 0 && sqrtf(dx * dx + dy * dy + dz * dz) > q->max_dist) return 0;
        if (q->max_angle >= 0) {
            double h = (atan2((double)dx, (double)dy) - (double)rdsf(q->from + 0x2c)) * 57.29577951308232;
            if (h < -180)
                h += 360;
            else if (h > 180)
                h -= 360;
            if (fabs(h) > q->max_angle) return 0;
        }
    }
    return 1;
}
static int depth_arg(const FMEArg *a) {
    if (a->type == FME_PARAM_ABSENT) return 0;
    int d = (int32_t)a->u;
    if (d == -127) return 0;
    if (d == -1) {
        uint32_t s = find_setting("uGridsToLoad:General", 1);
        return s ? (int)rds32(s + 4) : 0;
    }
    return d;
}
// GetFirstRef [type] [depth] [taken] / GetFirstRefInCell cell ...: starts a walk the calling script owns;
// GetNextRef continues it and gives nothing once it is over (or was never started).
typedef struct {
    uint32_t owner;
    CellWalk w;
    RefWant q;
} Scan;
static Scan scans[64];
static int nscans;
static uint32_t scan_owner(const FMECall *c) {
    uint32_t id = c->script ? FORM_ID(c->script) : 0;
    return (id >> 24) == 0xff && fx->is_console() ? 0xFFFEEDu : id;
}
static uint32_t scan_step(Scan *sc) {
    while (sc->w.cur) {
        int g = 0;
        for (uint32_t n = sc->w.started ? rds32(sc->w.node + 4) : sc->w.cur + 0xac; n && g < 200000;
             n = rds32(n + 4), g++) {
            uint32_t ref = rds32(n);
            sc->w.node = n;
            sc->w.started = 1;
            if (ref && ref_wanted(&sc->q, ref)) return ref;
        }
        sc->w.started = 0;
        sc->w.node = 0;
        if (!walk_next_cell(&sc->w)) break;
    }
    return 0;
}
static uint32_t scan_run(const FMECall *c, uint32_t cell, const RefWant *q, int depth) {
    uint32_t owner = scan_owner(c);
    int i;
    for (i = 0; i < nscans; i++)
        if (scans[i].owner == owner) break;
    if (cell) {
        if (i == nscans) {
            if (nscans == 64) {
                scans[0] = scans[--nscans];
            }
            i = nscans++;
        }
        scans[i].owner = owner;
        scans[i].q = *q;
        walk_start(&scans[i].w, cell, depth);
    } else if (i == nscans) {
        fx->log("GetNextRef: GetFirstRef MUST be called before GetNextRef");
        return 0;
    }
    uint32_t ref = scan_step(&scans[i]);
    if (!ref) scans[i] = scans[--nscans];
    return ref;
}
static uint32_t player_cell(void) {
    uint32_t pl = fx->lookup_form(0x14);
    return pl ? rds32(pl + 0x40) : 0;
}
static int first_ref(const FMECall *c, double *r, int in_cell, int the_ref) {
    FMEArg a[4];
    memset(a, 0, sizeof a);
    *r = 0;
    if (!fx->lookup_form(0x14)) return 0;
    if (!fx->extract_args(c, a, in_cell ? 4 : 3)) return 0;
    const FMEArg *p = in_cell ? a + 1 : a;
    uint32_t cell = in_cell ? a[0].u : player_cell();
    if (!cell) return 0;
    RefWant q = {0};
    q.max_angle = -1;
    if (the_ref) {
        q.type = 202;
        q.the_ref = p[0].u;
    } else
        q.type = p[0].type == FME_PARAM_ABSENT ? 0 : p[0].u;
    q.taken = p[2].type != FME_PARAM_ABSENT && p[2].u;
    uint32_t ref = the_ref && !q.the_ref ? 0 : scan_run(c, cell, &q, depth_arg(&p[1]));
    ret_form(r, ref);
    return 1;
}
static int c_getfirstref(const FMECall *c, double *r) {
    first_ref(c, r, 0, 0);
    if (fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("GetFirstRef >> %08x", id);
    }
    return 1;
}
static int c_getfirstrefincell(const FMECall *c, double *r) {
    first_ref(c, r, 1, 0);
    if (fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("GetFirstRef >> %08x", id);
    }
    return 1;
}
static int c_getingrid(const FMECall *c, double *r) {
    if (first_ref(c, r, 0, 1)) {
        uint32_t id;
        memcpy(&id, r, 4);
        *r = id ? 1.0 : 0.0;
    }
    return 1;
}
static int c_getingridincell(const FMECall *c, double *r) {
    if (first_ref(c, r, 1, 1)) {
        uint32_t id;
        memcpy(&id, r, 4);
        *r = id ? 1.0 : 0.0;
    }
    return 1;
}
static int c_getnextref(const FMECall *c, double *r) {
    *r = 0;
    if (!player_cell()) return 1;
    ret_form(r, scan_run(c, 0, NULL, 0));
    if (fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("GetNextRef >> %08x", id);
    }
    return 1;
}
// GetNumRefs / GetRefs [type] [depth] [taken] [distance] [angle] [base form] and the ...InCell forms
static int count_refs(const FMECall *c, double *r, int in_cell, int list) {
    FMEArg a[7];
    memset(a, 0, sizeof a);
    *r = 0;
    uint32_t arr = list ? fme_arr_new(ARR_ARRAY, c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff) : 0;
    if (list) *r = arr;
    if (!player_cell()) return 1;
    if (!fx->extract_args(c, a, in_cell ? 7 : 6)) return 1;
    const FMEArg *p = in_cell ? a + 1 : a;
    uint32_t cell = in_cell ? a[0].u : player_cell();
    if (!cell) return 1;
    RefWant q = {0};
    q.type = p[0].type == FME_PARAM_ABSENT ? 0 : p[0].u;
    q.taken = p[2].type != FME_PARAM_ABSENT && p[2].u;
    q.from = c->this_obj;
    q.max_dist = p[3].type == FME_PARAM_ABSENT ? 0 : (float)num(&p[3]);
    q.max_angle = p[4].type == FME_PARAM_ABSENT ? -1 : (float)num(&p[4]);
    q.base = p[5].type == FME_PARAM_ABSENT ? 0 : p[5].u;
    CellWalk w;
    walk_start(&w, cell, depth_arg(&p[1]));
    int n = 0;
    while (w.cur) {
        int g = 0;
        for (uint32_t node = w.cur + 0xac; node && g < 200000; node = rds32(node + 4), g++) {
            uint32_t ref = rds32(node);
            if (!ref || !ref_wanted(&q, ref)) continue;
            if (list) {
                Val v = {.type = V_FORM, .form = FORM_ID(ref)};
                fme_arr_push(arr, &v);
            } else
                n++;
        }
        walk_next_cell(&w);
    }
    if (!list) *r = n;
    return 1;
}
static int c_getnumrefs(const FMECall *c, double *r) {
    return count_refs(c, r, 0, 0);
}
static int c_getnumrefsincell(const FMECall *c, double *r) {
    return count_refs(c, r, 1, 0);
}
static int c_getrefs(const FMECall *c, double *r) {
    return count_refs(c, r, 0, 1);
}
static int c_getrefsincell(const FMECall *c, double *r) {
    return count_refs(c, r, 1, 1);
}

// GetGridsToLoad: the uGridsToLoad setting as the game holds it (0x11c63d0)
static int c_getgridstoload(const FMECall *c, double *r) {
    (void)c;
    *r = rds32(0x011c63d0u);
    return 1;
}
// AddSpellNS spell: the game's own AddSpell with its corner message kept quiet. NVSE turns the message function
// (0x7052f0) into an immediate return for the duration; here a hook at its entry (hooks.txt) does that while
// fme_mute_ui is set.
int fme_mute_ui;
static int c_addspellns(const FMECall *c, double *r) {
    static uint32_t add_spell;
    if (!add_spell)
        for (uint32_t op = 0x1000; op < 0x1280 && !add_spell; op++) {
            uint32_t e = 0x21000000u + (op - 0x1000) * 40, nm = rds32(e);
            if (nm && !strcasecmp((const char *)gp(nm), "AddSpell")) add_spell = rds32(e + 0x18);
        }
    *r = 0;
    if (!add_spell) return 1;
    uint32_t res = gcalloc(1, 8);
    if (!res) return 1;
    uint32_t a[8] = {c->params, c->script_data, c->this_obj, c->containing_obj,
                     c->script, c->locals,      res,         c->opcode_offset_ptr};
    fme_mute_ui = 1;
    int ok = (int)(fx->call(add_spell, 8, a) & 0xff);
    fme_mute_ui = 0;
    *r = rdsd(res);
    gfree(res);
    return ok;
}

// ---- small setters (behaviour from xNVSE's source, Commands_MiscRef.cpp; written here) ----
// SetEyesFlags / SetHairFlags form flags: the flag byte of an eyes (form type 0x0b, +0x30) or hair (0x0a, +0x48)
// form; only values below 255 are taken.
static int c_seteyesflags(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = a[0].u, v = nvse_param_count(c->opcode) > 1 && a[1].type != FME_PARAM_ABSENT ? a[1].u : 0xffffffffu;
    if (f && v < 0xff && FORM_TYPE(f) == 0x0b) wrs8(f + 0x30, (uint8_t)v);
    return 1;
}
static int c_sethairflags(const FMECall *c, double *r) {
    ARGS;
    uint32_t f = a[0].u, v = nvse_param_count(c->opcode) > 1 && a[1].type != FME_PARAM_ABSENT ? a[1].u : 0xffffffffu;
    if (f && v < 0xff && FORM_TYPE(f) == 0x0a) wrs8(f + 0x48, (uint8_t)v);
    return 1;
}
// Get / SetActorFIKstatus: foot IK on the calling actor: its ragdoll controller (+0xac), the status byte at +0x220,
// settable only while the byte at +0x21f is set
static int c_getfik(const FMECall *c, double *r) {
    *r = 0;
    uint32_t a_ = c->this_obj;
    if (!a_) return 0;
    uint32_t rc = FORM_TYPE(a_) == 59 || FORM_TYPE(a_) == 60 ? rds32(a_ + 0xac) : 0;
    if (rc) *r = rds8(rc + 0x220);
    return 1;
}
static int c_setfik(const FMECall *c, double *r) {
    ARGS;
    uint32_t a_ = c->this_obj;
    if (!a_) return 0;
    uint32_t rc = FORM_TYPE(a_) == 59 || FORM_TYPE(a_) == 60 ? rds32(a_ + 0xac) : 0;
    if (rc && rds8(rc + 0x21f)) wrs8(rc + 0x220, a[0].u ? 1 : 0);
    return 1;
}
// SetDoorTeleport door [x y z rot]: the calling door reference leads to the given (persistent) door: its ExtraTeleport
// (0x2b; data through +0xc: linked door +0, position +4, rotation x +0x10, y +0x14, z +0x18) is made if absent.
// Without a position the linked door's own is used; without a rotation its heading, else the given degrees. Refused
// for a door with a random teleport marker (0x3b). 1 when set.
static int c_setdoorteleport(const FMECall *c, double *r) {
    FMEArg a[5];
    memset(a, 0, sizeof a);
    *r = 0;
    uint32_t me = c->this_obj;
    if (!me || !rds32(me + 0x20) || FORM_TYPE(rds32(me + 0x20)) != 0x1c) return 1;
    if (xlist_get(me + 0x44, 0x3b)) return 1;
    if (!fx->extract_args(c, a, 5)) return 1;
    uint32_t door = a[0].u;
    if (!door || !(FORM_FLAGS(door) & 0x400)) return 1;
    float v[4];
    for (int i = 0; i < 4; i++)
        v[i] = a[1 + i].type == FME_PARAM_ABSENT ? 999.0f : (float)num(&a[1 + i]);
    uint32_t t = xlist_get(me + 0x44, 0x2b);
    if (!t) {
        t = new_extra(0x2b, 0x10, 0x010158a8u);
        uint32_t d = t ? fx->alloc(0x20) : 0;
        if (!d) return 1;
        memset(fx->g2h(d), 0, 0x20);
        wrsf(d + 0x14, -0.0f);
        wrs32(t + 0xc, d);
        fx->call_this(0x0040ff60u, me + 0x44, 1, &t);
    }
    uint32_t d = rds32(t + 0xc);
    if (!d) return 1;
    wrs32(d, door);
    if (v[0] == 999 && v[1] == 999 && v[2] == 999) {
        v[0] = rdsf(door + 0x30);
        v[1] = rdsf(door + 0x34);
        v[2] = rdsf(door + 0x38);
    }
    v[3] = v[3] == 999 ? rdsf(door + 0x2c) : v[3] * 0.017453292f;
    wrsf(d + 4, v[0]);
    wrsf(d + 8, v[1]);
    wrsf(d + 0xc, v[2]);
    wrsf(d + 0x18, v[3]);
    *r = 1;
    return 1;
}
// Developer tools that write documentation or dump tables on Windows. Here they do nothing:
// DumpDocs, DumpCommandWikiDoc, DumpCommandWikiDocs, DumpEventHandlers, PrintActiveTile.
static int c_dev_noop(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}

// ---- ShowLevelUpMenu, EndVATScam, Update3D, RunScript, CallFunctionCond, the local map picture commands
static int c_showlevelup(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    fx->call(0x00784c80u, 0, NULL);
    return 1;
}
static int c_reload_plugin_config(const FMECall *c, double *r) {
    ARGS;
    if (!strcasecmp(a[0].s, "itr-nvse")) {
        int fme_reload_itr(void);
        *r = fme_reload_itr();
    }
    return 1;
}
// EndVATScam: every queued VATS action is taken back, then VATS is accepted if it was at the limb selection
static int c_endvatscam(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    uint32_t v = 0x011f2250u, out = fx->alloc(8);
    if (!out) return 1;
    for (int guard = 0; rds32(v) && guard < 1000; guard++) {
        uint32_t q[2] = {out, out + 4};
        fx->call_this(0x009c88a0u, v, 2, q);
    }
    fx->free(out);
    if (rds32(v + 8) == 2) fx->call(0x00705780u, 0, NULL);
    return 1;
}
// Update3D: the reference's model is dropped and queued to load again. NVSE patches the game so that the player's
// own model may be dropped too, from the first use on the player; hooks.txt does the same through this flag.
int fme_player_unload3d;
static int c_update3d(const FMECall *c, double *r) {
    *r = 0;
    uint32_t o = c->this_obj;
    if (!o) return 1;
    if (o == rds32(0x011dea3cu)) fme_player_unload3d = 1;
    uint32_t q[2] = {0, 1};
    fx->call_this(rds32(rds32(o) + 0x1cc), o, 2, q);   // Set3D(NULL, true)
    uint32_t ml = rds32(0x011c3b3cu), w[3] = {o, 1, 0};
    if (ml) fx->call_this(0x00444850u, ml, 3, w);   // ModelLoader::QueueReference
    *r = 1;
    return 1;
}
// RunScript form: the script of the form (its object script, a script effect's script, or the script itself) is
// run once on the calling reference; with no form, the calling reference's own script.
static int c_runscript(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 1)) return 1;
    uint32_t f = a[0].u;
    if (f && rds8(f + 4) >= 0x3a && rds8(f + 4) <= 0x41) f = rds32(f + 0x20);
    if (!f) {
        if (!c->this_obj) return 1;
        f = rds32(c->this_obj + 0x20);
        if (!f) return 1;
    }
    uint32_t sf = fme_component(f, "TESScriptableForm"), script = 0;
    if (sf)
        script = rds32(sf + 4);
    else if (rds8(f + 4) == 0x10)
        script = rds32(f + 0x98) == 1 ? rds32(f + 0x60) : 0;
    else if (rds8(f + 4) == 0x11)
        script = f;
    if (script) {
        uint32_t q[4] = {c->this_obj, 0, 0, 0};
        *r = (fx->call_this(0x005ac1e0u, script, 4, q) & 0xff) != 0;
    }
    return 1;
}
// CallFunctionCond: a condition function; called from a script it does nothing and gives 0, as in NVSE
static int c_callfunctioncond(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}
// SetOutputLocalMapPicturesGrids n / OutputLocalMapPicturesOverride: the game's OutputLocalMapPictures with n*n
// cells instead of the 25 it is built for (n odd, at most uGridsToLoad). NVSE changes the game's own count for good
// once the override ran; here only the override command uses it.
static int olmp_cells = -1;
static int c_setolmpgrids(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1)) return 1;
    int g = (int)(int32_t)a[0].u;
    if (g > 0 && (uint32_t)g <= rds32(0x011c63d0u) && (g & 1)) {
        olmp_cells = (int8_t)(g * g);
        *r = 1;
    }
    return 1;
}
static int c_olmpoverride(const FMECall *c, double *r) {
    (void)c;
    (void)r;
    uint32_t n = olmp_cells != -1 ? (uint8_t)olmp_cells : 0x19;
    wrs8(0x012004fcu, 1);
    fx->call(0x005d45c0u, 0, NULL);
    for (uint32_t i = 0; i < n; i++)
        fx->call(0x005d45e0u, 0, NULL);
    wrs8(0x012004fcu, 0);
    return 1;
}

FMEExecute nvse_game_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"ShowLevelUpMenu", c_showlevelup},
        {"EndVATScam", c_endvatscam},
        {"Update3D", c_update3d},
        {"RunScript", c_runscript},
        {"CallFunctionCond", c_callfunctioncond},
        {"SetOutputLocalMapPicturesGrids", c_setolmpgrids},
        {"OutputLocalMapPicturesOverride", c_olmpoverride},
        {"GetNumericGameSetting", c_getgmst},
        {"SetNumericGameSetting", c_setgmst},
        {"GetNumericIniSetting", c_getini},
        {"SetNumericIniSetting", c_setini},
        {"IsQuestItem", c_isquestitem},
        {"SetQuestItem", c_setquestitem},
        {"IsPersistent", c_ispersistent},
        {"GetFlagsLow", c_getflagslow},
        {"GetFlagsHigh", c_getflagshigh},
        {"SetFlagsLow", c_setflagslow},
        {"SetFlagsHigh", c_setflagshigh},
        {"IsClonedForm", c_iscloned},
        {"GetSourceModIndex", c_sourcemodindex},
        {"GetLocalRefIndex", c_localrefindex},
        {"BuildRef", c_buildref},
        {"GetNumLoadedMods", c_nummods},
        {"GetModIndex", c_modindex},
        {"IsModLoaded", c_ismodloaded},
        {"GetParentCell", c_parentcell},
        {"GetParentCellOwner", c_parentcellowner},
        {"GetOwningFactionRequiredRank", c_ownerrank},
        {"GetParentCellOwningFactionRequiredRank", c_parentcellownerrank},
        {"SetOwningFactionRequiredRank", c_setownerrank},
        {"HasOwnership", c_hasownership},
        {"IsOwned", c_isowned},
        {"GetOpenKey", c_getopenkey},
        {"SetOpenKey", c_setopenkey},
        {"ClearOpenKey", c_clearopenkey},
        {"GetTFC", c_gettfc},
        {"GetHeadingAngleX", c_headinganglex},
        {"GetParentWorldspace", c_parentworld},
        {"GetOwner", c_getowner},
        {"GetRefCount", c_getrefcount},
        {"SetRefCount", c_setrefcount},
        {"IsScripted", c_isscripted},
        {"GetScript", c_getscript},
        {"RemoveScript", c_removescript},
        {"SetScript", c_setscript},
        {"GetGameLoaded", c_gameloaded},
        {"Label", fme_c_label},
        {"Goto", fme_c_goto},
        {"GetGameRestarted", c_gamerestarted},
        {"GetConsoleEcho", c_getconsoleecho},
        {"SetConsoleEcho", c_setconsoleecho},
        {"GetGridsToLoad", c_getgridstoload},
        {"SetEyesFlags", c_seteyesflags},
        {"SetHairFlags", c_sethairflags},
        {"GetActorFIKstatus", c_getfik},
        {"SetActorFIKstatus", c_setfik},
        {"SetDoorTeleport", c_setdoorteleport},
        {"DumpDocs", c_dev_noop},
        {"DumpCommandWikiDoc", c_dev_noop},
        {"DumpCommandWikiDocs", c_dev_noop},
        {"DumpEventHandlers", c_dev_noop},
        {"ReloadPluginConfig", c_reload_plugin_config},
        {"PrintActiveTile", c_dev_noop},
        {"AddSpellNS", c_addspellns},
        {"GetFirstRef", c_getfirstref},
        {"GetFirstRefInCell", c_getfirstrefincell},
        {"GetNextRef", c_getnextref},
        {"GetInGrid", c_getingrid},
        {"GetInGridInCell", c_getingridincell},
        {"GetNumRefs", c_getnumrefs},
        {"GetNumRefsInCell", c_getnumrefsincell},
        {"GetRefs", c_getrefs},
        {"GetRefsInCell", c_getrefsincell},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
