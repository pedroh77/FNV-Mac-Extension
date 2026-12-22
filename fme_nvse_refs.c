// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible commands on references: inventories, equipped items, item health, doors.
// Extra data (BaseExtraList at TESObjectREFR +0x44): ExtraContainerChanges 0x15 (InventoryChanges* at +0xc),
// ExtraWorn 0x16, ExtraWornLeft 0x17, ExtraHealth 0x25 (float at +0xc), ExtraTeleport 0x2b (TeleportableReference*
// at +0xc: door, position, rotation). InventoryChanges: list of InventoryStackRecord {extra lists*, count delta,
// object} through its pointer at +0. Game functions from the fnv_decomp.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
uint32_t fme_component(uint32_t form, const char *cls);
extern int fme_args_any_form;
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_ARMO = 24, FT_WEAP = 40, FT_REFR = 58, FT_LAST_REF = 64 };
enum { XD_CHANGES = 0x15, XD_WORN = 0x16, XD_WORNLEFT = 0x17, XD_HEALTH = 0x25, XD_TELEPORT = 0x2b };
#define FNV_EXTRA_GET 0x00410220u     // BaseExtraList::GetExtraData(type) (thiscall)
#define FNV_INV_COUNT 0x004c8fd0u     // InventoryChanges::GetCount(bool playable) (thiscall)
#define FNV_INV_BYINDEX 0x004c94f0u   // InventoryChanges::GetItembyIndex(int) (thiscall)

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
static void echo_num(const char *n, double v) {
    if (fx->is_console()) fx->console_print("%s >> %g", n, v);
}
static void echo_form(const char *n, double *r) {
    if (fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("%s >> %08X", n, id);
    }
}
#define A(n)                                                                                                           \
    FMEArg a[n] = {{0}};                                                                                               \
    *r = 0;                                                                                                            \
    {                                                                                                                  \
        int k_ = nvse_param_count(c->opcode);                                                                          \
        if (k_ > n) k_ = n;                                                                                            \
        if (k_ && !fx->extract_args(c, a, k_)) return 1;                                                               \
    }

static uint32_t xget(uint32_t list, uint32_t type) {
    return list ? fx->call_this(FNV_EXTRA_GET, list, 1, &type) : 0;
}
static uint32_t ref_extra(uint32_t ref, uint32_t type) {
    return is_ref(ref) ? xget(ref + 0x44, type) : 0;
}
static uint32_t inv(uint32_t ref) {
    uint32_t x = ref_extra(ref, XD_CHANGES);
    return x ? rds32(x + 0xc) : 0;
}

// each equipped stack: its object and the extra list that marks it worn
typedef int (*worn_fn)(uint32_t obj, uint32_t xlist, void *ctx);
static void each_worn(uint32_t ref, worn_fn f, void *ctx) {
    uint32_t ic = inv(ref);
    if (!ic) return;
    for (uint32_t n = rds32(ic); n; n = rds32(n + 4)) {   // InventoryChanges +0: the list of stacks
        uint32_t e = rds32(n);
        if (!e) continue;
        uint32_t obj = rds32(e + 8), xl = rds32(e);
        for (uint32_t m = xl; m; m = rds32(m + 4)) {
            uint32_t list = rds32(m);
            if (!list) continue;
            if (xget(list, XD_WORN) || xget(list, XD_WORNLEFT)) {
                if (f(obj, list, ctx)) return;
                break;
            }
        }
    }
}
static int slot_of(uint32_t obj, int slot) {
    if (!obj) return 0;
    if (FORM_TYPE(obj) == FT_WEAP) return slot == 5;
    uint32_t b = fme_component(obj, "TESBipedModelForm");
    return b && slot >= 0 && slot < 32 && (rds32(b + 4) & (1u << slot));
}
typedef struct {
    int slot;
    uint32_t obj, list;
} SlotQ;
static int slot_cb(uint32_t obj, uint32_t list, void *x) {
    SlotQ *q = x;
    if (slot_of(obj, q->slot)) {
        q->obj = obj;
        q->list = list;
        return 1;
    }
    return 0;
}
uint32_t fme_equipped_object(uint32_t ref, int slot) {
    SlotQ q = {slot, 0, 0};
    if (ref) each_worn(ref, slot_cb, &q);
    return q.obj;
}
static int c_equipped(const FMECall *c, double *r) {
    A(1) SlotQ q = {(int)num(&a[0]), 0, 0};
    each_worn(c->this_obj, slot_cb, &q);
    ret_form(r, q.obj);
    echo_form("GetEquippedObject", r);
    return 1;
}
static float base_health(uint32_t obj) {
    uint32_t h = obj ? fme_component(obj, "TESHealthForm") : 0;
    return h ? (float)rds32(h + 4) : 0;
}
static int c_equipped_health(const FMECall *c, double *r) {
    A(1) SlotQ q = {(int)num(&a[0]), 0, 0};
    each_worn(c->this_obj, slot_cb, &q);
    if (q.obj) {
        uint32_t h = xget(q.list, XD_HEALTH);
        *r = h ? rdsf(h + 0xc) : base_health(q.obj);
    }
    echo_num("GetEquippedCurrentHealth", *r);
    return 1;
}
static int c_set_equipped_health(const FMECall *c, double *r) {
    A(2) SlotQ q = {(int)num(&a[1]), 0, 0};
    each_worn(c->this_obj, slot_cb, &q);
    uint32_t h = q.obj ? xget(q.list, XD_HEALTH) : 0;
    if (h) wrsf(h + 0xc, (float)num(&a[0]));
    return 1;
}
// GetEquippedWeaponModFlags: ExtraWeaponModFlags (0x8d, a byte at +0xc) of the weapon in hand; 0 without mods
static int c_equipped_modflags(const FMECall *c, double *r) {
    A(1) SlotQ q = {5, 0, 0};
    each_worn(c->this_obj, slot_cb, &q);
    uint32_t m = q.obj ? xget(q.list, 0x8d) : 0;
    *r = m ? rds8(m + 0xc) : 0;
    echo_num("GetEquippedWeaponModFlags", *r);
    return 1;
}
// SetEquippedWeaponModFlags flags (0..7): the weapon in hand's mod flags (ExtraWeaponModFlags 0x8d, a byte at +0xc):
// changed in place, removed for 0, added when absent. (behaviour from xNVSE's source, Commands_Inventory.cpp)
static int c_set_equipped_modflags(const FMECall *c, double *r) {
    A(1) if (!c->this_obj || a[0].u > 7) return 1;
    SlotQ q = {5, 0, 0};
    each_worn(c->this_obj, slot_cb, &q);
    if (!q.obj || !q.list) return 1;
    uint32_t m = xget(q.list, 0x8d), flags = a[0].u;
    if (m) {
        if (flags)
            wrs8(m + 0xc, (uint8_t)flags);
        else {
            uint32_t ra[2] = {m, 1};
            fx->call_this(0x00410020u, q.list, 2, ra);
        }
    } else if (flags) {
        m = fx->alloc(0x10);
        if (!m) return 1;
        memset(fx->g2h(m), 0, 0x10);
        wrs32(m, 0x010159a4u);
        wrs8(m + 4, 0x8d);
        wrs8(m + 0xc, (uint8_t)flags);
        fx->call_this(0x0040ff60u, q.list, 1, &m);
    }
    return 1;
}
// Get / SetPlayerCurrentAmmoRounds: the count in the player's current-ammo record (the process's virtual 0x14c, +4)
static uint32_t player_ammo(void) {
    uint32_t pl = fx->lookup_form(0x14), pr = pl ? rds32(pl + 0x68) : 0;
    return pr ? fx->call_this(rds32(rds32(pr) + 0x14c), pr, 0, NULL) : 0;
}
static int c_player_ammo_rounds(const FMECall *c, double *r) {
    (void)c;
    uint32_t ai = player_ammo();
    *r = ai ? rds32(ai + 4) : 0;
    return 1;
}
static int c_set_player_ammo_rounds(const FMECall *c, double *r) {
    A(1) uint32_t ai = player_ammo();
    if (ai) wrs32(ai + 4, a[0].u);
    return 1;
}
// TempCloneForm form [inherit mod index]: a copy of the form (or of the caller's base) as a new form with a created
// id (FFxxxxxx): the game's form factory (0x465110), the form's own CopyFrom (virtual 0x108), the object bounds
// copied too, then added to the data handler (0x4603b0). In this NVSE the "temporary" part makes no difference.
// Not done: the second argument (an id in the calling script's mod instead of FF).
static int c_tempcloneform(const FMECall *c, double *r) {
    FMEArg a[2] = {{0}};
    *r = 0;
    fx->extract_args(c, a, 2);
    uint32_t f = a[0].u;
    if (!f) {
        if (!c->this_obj) return 1;
        f = rds32(c->this_obj + 0x20);
    }
    if (!f) return 1;
    uint32_t ty = FORM_TYPE(f), n = fx->call(0x00465110u, 1, &ty);
    if (!n) return 1;
    fx->call_this(rds32(rds32(n) + 0x108), n, 1, &f);
    uint32_t bn = fme_component(n, "TESBoundObject"), bs = fme_component(f, "TESBoundObject");
    if (bn && bs)
        for (int i = 0; i < 6; i++)
            wrs16(bn + 0x24 + 2 * (uint32_t)i, rds16(bs + 0x24 + 2 * (uint32_t)i));
    uint32_t dh = rds32(0x011c3f2cu);
    if (dh) fx->call_this(0x004603b0u, dh, 1, &n);
    ret_form(r, n);
    if (fx->is_console()) fx->console_print("Created cloned form: %08x", FORM_ID(n));
    return 1;
}
typedef struct {
    uint32_t want;
    int found;
} EqQ;
static int eq_cb(uint32_t obj, uint32_t list, void *x) {
    (void)list;
    EqQ *q = x;
    if (obj == q->want) {
        q->found = 1;
        return 1;
    }
    return 0;
}
__attribute__((unused)) static int c_isequipped(const FMECall *c, double *r) {
    A(1) EqQ q = {a[0].u, 0};
    each_worn(c->this_obj, eq_cb, &q);
    *r = q.found;
    echo_num("IsEquipped", *r);
    return 1;
}

// The base forms of everything a reference carries, for JIP's GetAllItems: optionally one form type only, without the
// non-playable ones (armor, weapons, ammo), without quest items, without what is equipped. Returns how many.
typedef struct {
    uint32_t want;
    int found;
} WornQ;
static int wornq_cb(uint32_t obj, uint32_t list, void *x) {
    (void)list;
    WornQ *q = x;
    if (obj == q->want) {
        q->found = 1;
        return 1;
    }
    return 0;
}
int fme_all_items(uint32_t ref, uint32_t *out, int max, int type, int no_nonplayable, int no_quest, int no_equipped) {
    uint32_t ic = is_ref(ref) ? inv(ref) : 0;
    if (!ic) return 0;
    uint32_t zero = 0;
    int total = (int32_t)fx->call_this(FNV_INV_COUNT, ic, 1, &zero), n = 0;
    if (total > 0) total--;   // GetCount() returns count + 1; the last slot is not an item
    for (uint32_t i = 0; (int)i < total && n < max; i++) {
        uint32_t e = fx->call_this(FNV_INV_BYINDEX, ic, 1, &i), f = e ? rds32(e + 8) : 0;
        if (!f) continue;
        int ft = FORM_TYPE(f);
        if (type && ft != type) continue;
        if (no_nonplayable) {
            if (ft == FT_WEAP && (rds8(f + 0x100) & 0x80)) continue;
            if (ft == 41 && (rds8(f + 0xac) & 2)) continue;   // TESAmmo's flags: 2 = not playable
            if (ft == FT_ARMO) {
                uint32_t b = fme_component(f, "TESBipedModelForm");
                if (b && (rds8(b + 8) & 0x40)) continue;
            }
        }
        if (no_quest && (rds32(f + 8) & 0x400)) continue;
        if (no_equipped) {
            WornQ q = {f, 0};
            each_worn(ref, wornq_cb, &q);
            if (q.found) continue;
        }
        int seen = 0;
        for (int k = 0; k < n && !seen; k++)
            seen = out[k] == FORM_ID(f);   // an item with several stacks comes by once per stack
        if (!seen) out[n++] = FORM_ID(f);
    }
    return n;
}
int fme_invref_count(uint32_t ref);
static int c_numitems(const FMECall *c, double *r) {
    (void)r;
    uint32_t ic = inv(c->this_obj);
    uint32_t f = 0;
    int32_t n = ic ? (int32_t)fx->call_this(FNV_INV_COUNT, ic, 1, &f) : 0;
    *r = n > 0 ? n - 1 : 0;
    echo_num("GetNumItems", *r);
    return 1;
}
static int c_invobject(const FMECall *c, double *r) {
    A(1) uint32_t ic = inv(c->this_obj);
    uint32_t i = (uint32_t)(int64_t)num(&a[0]);
    uint32_t e = ic ? fx->call_this(FNV_INV_BYINDEX, ic, 1, &i) : 0;
    ret_form(r, e ? rds32(e + 8) : 0);
    echo_form("GetInventoryObject", r);
    return 1;
}
static int c_curhealth(const FMECall *c, double *r) {
    (void)r;
    uint32_t ref = c->this_obj;
    *r = 0;
    if (!is_ref(ref)) return 1;
    uint32_t h = ref_extra(ref, XD_HEALTH);
    *r = h ? rdsf(h + 0xc) : base_health(rds32(ref + 0x20));
    if (!h && fme_invref_count(ref) >= 0)
        *r = (float)(*r * 0.999);   // an inventory stack without a health record: 149.85 of 150 on Windows
    echo_num("GetCurrentHealth", *r);
    return 1;
}
static int c_set_curhealth(const FMECall *c, double *r) {
    A(1) uint32_t h = ref_extra(c->this_obj, XD_HEALTH);
    if (h) wrsf(h + 0xc, (float)num(&a[0]));
    return 1;
}

// ---- inventory references (xNVSE): an item stack in a container, seen as a reference for one frame ----
// GetInvRefsForItem gives one per stack of the item: each extra-data list of its InventoryChanges record (its count is
// ExtraCount, else 1) and one for what is left without extra data. A reference is a real TESObjectREFR of the item with
// a copy of the stack's extra data, under a temporary form id, in no cell; ref.GetCurrentHealth, GetRefCount, GetType,
// GetBaseObject see it like any reference. EquipMe / UnequipMe / IsEquipped act on the stack it stands for.
// They last until the next frame, as on Windows.
#define FNV_REFR_CTOR 0x0055a2f0u     // TESObjectREFR::TESObjectREFR()
#define FNV_SET_FORMID 0x00485c10u    // TESForm::SetFormID(id, bool) (thiscall): leaves / enters the form id map
#define FNV_XLIST_COPY 0x00411ec0u    // ExtraDataList::CopyList(source) (thiscall)
#define FNV_XLIST_CLEAR 0x0040fae0u   // BaseExtraList::RemoveAll(bool) (thiscall)
#define FNV_ACTOR_EQUIP 0x0088c650u   // Actor::QueueEquipObject(item, count, extra list, apply, lock, sound) (thiscall)
#define FNV_ACTOR_UNEQUIP 0x0088c790u   // Actor::QueueUnEquipObject(same)
enum { XD_COUNT_ = 0x24, XD_MODFLAGS = 0x8d, INVREF_MAX = 1024 };
typedef struct {
    uint32_t ref, owner, obj, xlist;
    int count, live;
} InvRef;
static InvRef invrefs[INVREF_MAX];
static int n_invrefs;
static uint32_t invref_next_id = 0xFFE00000u;
static InvRef *invref_of(uint32_t ref) {
    for (int i = 0; ref && i < n_invrefs; i++)
        if (invrefs[i].live && invrefs[i].ref == ref) return &invrefs[i];
    return NULL;
}
uint32_t fme_invref_stack_list(uint32_t ref) {   // an inventory reference's stack: its extra-data list (0: none)
    InvRef *v = invref_of(ref);
    return v ? v->xlist : 0;
}
int fme_invref_count(uint32_t ref) {
    InvRef *v = invref_of(ref);
    return v ? v->count : -1;
}
// what RemoveMeIR asked for, done at the next frame as NVSE does (its "deferred actions")
static struct {
    uint32_t owner, obj, xlist, dest;
    int count;
} ir_removals[64];
static int n_ir_removals;
static int stack_present(uint32_t owner, uint32_t obj, uint32_t xlist);
static void ir_do_removals(void) {
    for (int i = 0; i < n_ir_removals; i++) {
        uint32_t o = ir_removals[i].owner;
        if (!is_ref(o) || !stack_present(o, ir_removals[i].obj, ir_removals[i].xlist)) continue;
        // TESObjectREFR::RemoveItem (virtual 0x5f): item, extra list, count, 0, 0, target, 0, 0, 1, 0
        uint32_t a[10] = {ir_removals[i].obj,
                          ir_removals[i].xlist,
                          (uint32_t)ir_removals[i].count,
                          0,
                          0,
                          ir_removals[i].dest,
                          0,
                          0,
                          1,
                          0};
        fx->call_this(rds32(rds32(o) + 0x17c), o, 10, a);
    }
    n_ir_removals = 0;
}
void fme_invrefs_frame(void) {   // every frame: the references of the frame before stop being forms
    ir_do_removals();
    for (int i = 0; i < n_invrefs; i++)
        if (invrefs[i].live) {
            uint32_t z[2] = {0, 0};
            fx->call_this(FNV_SET_FORMID, invrefs[i].ref, 2, z);
            uint32_t t = 1;
            fx->call_this(FNV_XLIST_CLEAR, invrefs[i].ref + 0x44, 1, &t);
            wrs32(invrefs[i].ref + 0x20, 0);
            invrefs[i].live = 0;
        }
}
static uint32_t invref_new(uint32_t owner, uint32_t obj, uint32_t xlist, int count) {
    InvRef *v = NULL;
    for (int i = 0; i < n_invrefs && !v; i++)
        if (!invrefs[i].live) v = &invrefs[i];
    if (!v) {
        if (n_invrefs >= INVREF_MAX) return 0;
        v = &invrefs[n_invrefs++];
        v->ref = fx->alloc(0x80);
        if (!v->ref) {
            n_invrefs--;
            return 0;
        }
        memset(fx->g2h(v->ref), 0, 0x80);
        fx->call_this(FNV_REFR_CTOR, v->ref, 0, NULL);
    }
    uint32_t id;
    do {
        id = invref_next_id++;
        if (invref_next_id >= 0xFFF00000u) invref_next_id = 0xFFE00000u;
    } while (fx->lookup_form(id));
    uint32_t sa[2] = {id, 0};
    fx->call_this(FNV_SET_FORMID, v->ref, 2, sa);
    wrs32(v->ref + 0x20, obj);
    if (xlist) fx->call_this(FNV_XLIST_COPY, v->ref + 0x44, 1, &xlist);
    if (getenv("FME_ECHO_LOG"))
        fx->log("inventory ref: slot %d id %08X -> form id %08X flags %08X lookup %08X ref %08X count %d xlist %08X",
                (int)(v - invrefs), id, FORM_ID(v->ref), rds32(v->ref + 8), fx->lookup_form(id), v->ref, count, xlist);
    v->owner = owner;
    v->obj = obj;
    v->xlist = xlist;
    v->count = count;
    v->live = 1;
    return v->ref;
}
// the stacks of one item a reference carries, as inventory references: ids into out, how many
int fme_inv_refs_for_item(uint32_t owner, uint32_t item, uint32_t *out, int max) {
    uint32_t ic = is_ref(owner) ? inv(owner) : 0;
    if (!ic || !item) return 0;
    uint32_t zero = 0;
    int total = (int32_t)fx->call_this(FNV_INV_COUNT, ic, 1, &zero), have = 0, n = 0;
    if (total > 0) total--;   // GetCount() returns count + 1; the last slot is not an item
    for (uint32_t i = 0; (int)i < total; i++) {
        uint32_t e = fx->call_this(FNV_INV_BYINDEX, ic, 1, &i);
        if (e && rds32(e + 8) == item) {
            have = (int32_t)rds32(e + 4);
            break;
        }
    }
    if (have <= 0) return 0;
    int in_lists = 0;
    uint32_t lists[256];
    int counts[256], nl = 0;
    for (uint32_t s = rds32(ic); s; s = rds32(s + 4)) {
        uint32_t e = rds32(s);
        if (!e || rds32(e + 8) != item) continue;
        for (uint32_t m = rds32(e); m && nl < 256; m = rds32(m + 4)) {
            uint32_t list = rds32(m);
            if (!list) continue;
            uint32_t xc = xget(list, XD_COUNT_);
            int k = xc ? (int16_t)rds16(xc + 0xc) : 1;
            lists[nl] = list;
            counts[nl++] = k;
            in_lists += k;
        }
    }
    // order as on Windows: the stacks with extra data as the record lists them, then the rest
    for (int i = 0; i < nl && n < max; i++) {
        uint32_t f = invref_new(owner, item, lists[i], counts[i]);
        if (f) out[n++] = FORM_ID(f);
    }
    if (have - in_lists > 0 && n < max) {
        uint32_t f = invref_new(owner, item, 0, have - in_lists);
        if (f) out[n++] = FORM_ID(f);
    }
    return n;
}
// whether the owner still carries that stack: the item's record lists the extra list (or, with none, the item at all)
static int stack_present(uint32_t owner, uint32_t obj, uint32_t xlist) {
    uint32_t ic = inv(owner);
    if (!ic) return 0;
    for (uint32_t s = rds32(ic); s; s = rds32(s + 4)) {
        uint32_t e = rds32(s);
        if (!e || rds32(e + 8) != obj) continue;
        if (!xlist) return 1;
        for (uint32_t m = rds32(e); m; m = rds32(m + 4))
            if (rds32(m) == xlist) return 1;
    }
    return !xlist;   // only in the base container's own contents: no record yet
}
static InvRef *invref_valid(uint32_t ref) {
    InvRef *v = invref_of(ref);
    return v && (!v->owner || !v->xlist || stack_present(v->owner, v->obj, v->xlist)) ? v : NULL;
}
// IsInventoryRef: whether the calling reference is one of these
static int c_isinventoryref(const FMECall *c, double *r) {
    *r = c->this_obj && invref_valid(c->this_obj) != NULL;
    return 1;
}
// CreateTempRef item: a reference of that item in no container, for this frame
static int c_createtempref(const FMECall *c, double *r) {
    A(1) uint32_t f = a[0].u ? invref_new(0, a[0].u, 0, 1) : 0;
    ret_form(r, f);
    return 1;
}
// GetFirstRefForItem item / GetNextRefForItem item: the calling container's stacks of the item one at a time, the list
// kept per calling script; GetNext with another item, or with no list yet, starts over as GetFirst.
static struct {
    uint32_t owner, item;
    int next, n;
    uint32_t ids[64];
} ir_lists[32];
static int n_ir_lists;
static int ir_first(const FMECall *c, double *r, uint32_t item) {
    uint32_t owner = c->script ? FORM_ID(c->script) : 0;
    int i;
    for (i = 0; i < n_ir_lists; i++)
        if (ir_lists[i].owner == owner) break;
    if (i == n_ir_lists) {
        if (n_ir_lists == 32)
            i = 0;
        else
            n_ir_lists++;
    }
    ir_lists[i].owner = owner;
    ir_lists[i].item = 0;
    ir_lists[i].next = 0;
    ir_lists[i].n = 0;
    *r = 0;
    if (c->this_obj && item) {
        ir_lists[i].item = item;
        ir_lists[i].n = fme_inv_refs_for_item(c->this_obj, item, ir_lists[i].ids, 64);
    }
    if (ir_lists[i].n) {
        ir_lists[i].next = 1;
        uint32_t id = ir_lists[i].ids[0];
        memcpy(r, &id, 4);
    }
    return 1;
}
static int c_firstrefforitem(const FMECall *c, double *r) {
    A(1) return ir_first(c, r, a[0].u);
}
static int c_nextrefforitem(const FMECall *c, double *r) {
    A(1) if (!c->this_obj || !a[0].u) return 1;
    uint32_t owner = c->script ? FORM_ID(c->script) : 0;
    int i;
    for (i = 0; i < n_ir_lists; i++)
        if (ir_lists[i].owner == owner) break;
    if (i == n_ir_lists || ir_lists[i].item != a[0].u) return ir_first(c, r, a[0].u);
    if (ir_lists[i].next < ir_lists[i].n) {
        uint32_t id = ir_lists[i].ids[ir_lists[i].next++];
        memcpy(r, &id, 4);
    }
    return 1;
}
// RemoveMeIR [container]: the stack leaves its container at the next frame, into the given container or, with none,
// for good. Returns 1 when that was taken.
static int c_removemeir(const FMECall *c, double *r) {
    *r = 0;
    InvRef *v = c->this_obj ? invref_valid(c->this_obj) : NULL;
    if (!v) return 1;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1)) return 1;
    if (!v->owner || n_ir_removals >= 64) return 1;
    ir_removals[n_ir_removals].owner = v->owner;
    ir_removals[n_ir_removals].obj = v->obj;
    ir_removals[n_ir_removals].xlist = v->xlist;
    ir_removals[n_ir_removals].count = v->count;
    ir_removals[n_ir_removals++].dest = a[0].type != FME_PARAM_ABSENT ? a[0].u : 0;
    *r = 1;
    return 1;
}
// CopyIR container / CopyIRAlt container: a copy of the stack (its extra data without the "worn" marks, its count)
// is added to the container's inventory record; CopyIRAlt returns an inventory reference to the copy. A container
// with no inventory record yet gets nothing (0), as NVSE's code leaves it.
static uint32_t list_append(uint32_t head, uint32_t item) {   // a game list {item, next}: the node used
    if (!rds32(head) && !rds32(head + 4)) {
        wrs32(head, item);
        return head;
    }
    uint32_t n = head;
    while (rds32(n + 4))
        n = rds32(n + 4);
    uint32_t nn = fx->alloc(8);
    if (!nn) return 0;
    wrs32(nn, item);
    wrs32(nn + 4, 0);
    wrs32(n + 4, nn);
    return nn;
}
static uint32_t copy_ir(const FMECall *c, uint32_t dest, int *ok) {
    *ok = 0;
    InvRef *v = c->this_obj ? invref_valid(c->this_obj) : NULL;
    if (!v || !is_ref(dest)) return 0;
    uint32_t x = ref_extra(dest, XD_CHANGES), ic = x ? rds32(x + 0xc) : 0;
    if (!ic) return 0;
    uint32_t list = fx->alloc(0x20);
    if (!list) return 0;
    memset(fx->g2h(list), 0, 0x20);
    wrs32(list, 0x010143e8u);   // an empty ExtraDataList
    uint32_t src = v->ref + 0x44;
    fx->call_this(FNV_XLIST_COPY, list, 1, &src);
    uint32_t t = XD_WORN;
    fx->call_this(0x00410140u, list, 1, &t);
    t = XD_WORNLEFT;
    fx->call_this(0x00410140u, list, 1, &t);   // BaseExtraList::RemoveByType
    uint32_t objs = rds32(ic);
    if (!objs) {
        objs = fx->alloc(8);
        if (!objs) return 0;
        wrs32(objs, 0);
        wrs32(objs + 4, 0);
        wrs32(ic, objs);
    }
    uint32_t e = 0;
    for (uint32_t s = objs; s && !e; s = rds32(s + 4)) {
        uint32_t q = rds32(s);
        if (q && rds32(q + 8) == v->obj) e = q;
    }
    if (!e) {
        e = fx->alloc(12);
        if (!e) return 0;
        wrs32(e, 0);
        wrs32(e + 4, 0);
        wrs32(e + 8, v->obj);
        if (!list_append(objs, e)) return 0;
    }
    uint32_t ext = rds32(e);
    if (!ext) {
        ext = fx->alloc(8);
        if (!ext) return 0;
        wrs32(ext, 0);
        wrs32(ext + 4, 0);
        wrs32(e, ext);
    }
    if (!list_append(ext, list)) return 0;
    uint32_t xc = xget(list, XD_COUNT_);
    int k = xc ? (int16_t)rds16(xc + 0xc) : 1;
    wrs32(e + 4, (uint32_t)((int32_t)rds32(e + 4) + k));
    *ok = 1;
    return list;
}
static int c_copyir(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1) || !a[0].u) return 1;
    int ok;
    copy_ir(c, a[0].u, &ok);
    *r = ok;
    return 1;
}
static int c_copyiralt(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1) || !a[0].u) return 1;
    InvRef *v = c->this_obj ? invref_of(c->this_obj) : NULL;
    uint32_t obj = v ? v->obj : 0;
    int ok;
    uint32_t list = copy_ir(c, a[0].u, &ok);
    if (!ok) return 1;
    uint32_t xc = xget(list, XD_COUNT_);
    ret_form(r, invref_new(a[0].u, obj, list, xc ? (int16_t)rds16(xc + 0xc) : 1));
    return 1;
}
static int invref_worn(const InvRef *v) {
    return v && v->xlist && (xget(v->xlist, XD_WORN) || xget(v->xlist, XD_WORNLEFT));
}
int fme_invref_worn(uint32_t ref_id) {
    return invref_worn(invref_of(fx->lookup_form(ref_id)));
}
static int c_ir_isequipped(const FMECall *c, double *r) {
    (void)r;
    *r = invref_worn(invref_of(c->this_obj));
    echo_num("IsEquipped", *r);
    return 1;
}
static int ir_equip(const FMECall *c, double *r, int on) {
    *r = 0;
    InvRef *v = invref_of(c->this_obj);
    if (!v || !is_ref(v->owner) || FORM_TYPE(v->owner) < 59 || FORM_TYPE(v->owner) > 60) return 1;
    if (invref_worn(v) == on) return 1;
    uint32_t a[6] = {v->obj, FORM_TYPE(v->obj) == 41 ? (uint32_t)v->count : 1, v->xlist, 1, 0, 1};
    fx->call_this(on ? FNV_ACTOR_EQUIP : FNV_ACTOR_UNEQUIP, v->owner, 6, a);
    *r = 1;
    return 1;
}
static int c_equipme(const FMECall *c, double *r) {
    return ir_equip(c, r, 1);
}
static int c_unequipme(const FMECall *c, double *r) {
    return ir_equip(c, r, 0);
}
// whether anything a reference carries is marked as owned by that form (a stack's extra data names its owner)
int fme_inventory_has_owner(uint32_t ref, uint32_t owner) {
    uint32_t ic = is_ref(ref) ? inv(ref) : 0;
    if (!ic || !owner) return 0;
    for (uint32_t n = rds32(ic); n; n = rds32(n + 4)) {
        uint32_t e = rds32(n);
        if (!e || !rds32(e + 8)) continue;
        for (uint32_t m = rds32(e); m; m = rds32(m + 4)) {
            uint32_t list = rds32(m);
            if (list && fx->call_this(0x00418660u, list, 0, NULL) == owner) return 1;
        }
    }
    return 0;
}
// JIP's GetEquippedItemRef slot: what the calling actor wears in that slot, as an inventory reference (0 for an empty slot)
uint32_t fme_equipped_item_ref(uint32_t actor, int slot) {
    SlotQ q = {slot, 0, 0};
    if (!is_ref(actor)) return 0;
    each_worn(actor, slot_cb, &q);
    if (!q.obj) return 0;
    uint32_t xc = xget(q.list, XD_COUNT_), f = invref_new(actor, q.obj, q.list, xc ? (int16_t)rds16(xc + 0xc) : 1);
    return f ? FORM_ID(f) : 0;
}
// JIP's GetWeaponRefModFlags: the mod flags of a weapon reference (dropped or an inventory reference)
int fme_weapon_ref_modflags(uint32_t ref) {
    uint32_t m = ref_extra(ref, XD_MODFLAGS);
    return m ? rds8(m + 0xc) : 0;
}

// ammo: the equipped ammo is the worn ammo stack; a weapon's ammo (BGSAmmoForm) is one TESAmmo or a form list of them
enum { FT_AMMO_ = 41, FT_FLST_ = 85 };
static int in_list(uint32_t list, uint32_t form) {
    if (!list || FORM_TYPE(list) != FT_FLST_) return 0;
    for (uint32_t n = list + 0x18; n; n = rds32(n + 4))
        if (rds32(n) && rds32(n) == form) return 1;
    return 0;
}
static int ammo_cb(uint32_t obj, uint32_t list, void *x) {
    (void)list;
    if (obj && FORM_TYPE(obj) == FT_AMMO_) {
        *(uint32_t *)x = obj;
        return 1;
    }
    return 0;
}
static uint32_t
equipped_ammo(uint32_t ref) {   // the actor's process: BaseProcess::GetCurrentAmmo (vtable slot 83), a stack
    if (!is_ref(ref)) return 0;
    uint32_t proc =
        FORM_TYPE(ref) >= 59 && FORM_TYPE(ref) <= 60 ? rds32(ref + 0x68) : 0;   // ACHR, ACRE: MobileObject +0x68
    if (proc) {
        uint32_t st = fx->call_this(rds32(rds32(proc) + 83 * 4), proc, 0, NULL);
        if (st && rds32(st + 8)) return rds32(st + 8);
    }
    uint32_t a = 0;
    each_worn(ref, ammo_cb, &a);
    return a;
}
static uint32_t weapon_ammo(uint32_t weap) {
    uint32_t f = weap ? fme_component(weap, "BGSAmmoForm") : 0;
    return f ? rds32(f + 4) : 0;
}
static int can_use(uint32_t weap, uint32_t ammo) {
    uint32_t w = weapon_ammo(weap);
    return ammo && w && (w == ammo || in_list(w, ammo));
}
static int c_hasammo(const FMECall *c, double *r) {
    A(1) uint32_t e = equipped_ammo(c->this_obj);
    *r = e && e == a[0].u;
    echo_num("HasAmmoEquipped", *r);
    return 1;
}
static int c_ammoinlist(const FMECall *c, double *r) {
    A(1) *r = in_list(a[0].u, equipped_ammo(c->this_obj));
    echo_num("IsEquippedAmmoInList", *r);
    return 1;
}
static int c_eqcanuse(const FMECall *c, double *r) {
    A(1) *r = can_use(fme_equipped_object(c->this_obj, 5), a[0].u);
    echo_num("GetEquippedWeaponCanUseAmmo", *r);
    return 1;
}
static int c_equsesl(const FMECall *c, double *r) {
    A(1) uint32_t w = weapon_ammo(fme_equipped_object(c->this_obj, 5));
    *r = a[0].u && w == a[0].u;
    echo_num("GetEquippedWeaponUsesAmmoList", *r);
    return 1;
}
static int c_canuse(const FMECall *c, double *r) {   // ammo, optional weapon (else the calling reference's base object)
    A(2) uint32_t w = a[1].u ? a[1].u : (is_ref(c->this_obj) ? rds32(c->this_obj + 0x20) : 0);
    if (is_ref(w)) w = rds32(w + 0x20);
    *r = can_use(w, a[0].u);
    echo_num("GetWeaponCanUseAmmo", *r);
    return 1;
}

// doors
static uint32_t teleport(const FMECall *c, const FMEArg *a) {
    uint32_t ref = a && a->u ? a->u : c->this_obj;
    uint32_t x = ref_extra(ref, XD_TELEPORT);
    return x ? rds32(x + 0xc) : 0;
}
static int c_linkeddoor(const FMECall *c, double *r) {
    A(1) uint32_t t = teleport(c, &a[0]);
    ret_form(r, t ? rds32(t) : 0);
    echo_form("GetLinkedDoor", r);
    return 1;
}
static int c_teleportcell(const FMECall *c, double *r) {
    A(1) uint32_t t = teleport(c, &a[0]);
    uint32_t d = t ? rds32(t) : 0;
    ret_form(r, is_ref(d) ? rds32(d + 0x40) : 0);
    echo_form("GetTeleportCell", r);
    return 1;
}
static int c_isloaddoor(const FMECall *c, double *r) {
    A(1) *r = teleport(c, &a[0]) != 0;
    echo_num("IsLoadDoor", *r);
    return 1;
}
#define DOOR_F(fn, off, nm)                                                                                            \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(1) uint32_t t = teleport(c, &a[0]);                                                                          \
        *r = t ? rdsf(t + off) : 0;                                                                                    \
        echo_num(nm, *r);                                                                                              \
        return 1;                                                                                                      \
    }
DOOR_F(c_door_x, 4, "GetDoorTeleportX")
DOOR_F(c_door_y, 8, "GetDoorTeleportY")
DOOR_F(c_door_z, 12, "GetDoorTeleportZ") static int c_door_rot(const FMECall *c, double *r) {
    A(1) uint32_t t = teleport(c, &a[0]);
    *r = t ? rdsf(t + 0x18) * 57.29577951308232 : 0;
    echo_num("GetDoorTeleportRot", *r);
    return 1;
}

// ---- items with health and an owner in a container ("tokens"), EquipItem2, HasEffectShader, EvaluateInventory.
// Behaviour follows xNVSE's InventoryInfo.cpp and Commands_Inventory.cpp as read, its oddities included (noted
// where kept); the code is this port's own.
static uint32_t inv_entry(uint32_t owner, uint32_t item, int positive) {   // the inventory record's entry for an item
    uint32_t ic = is_ref(owner) ? inv(owner) : 0;
    if (!ic || !item) return 0;
    for (uint32_t s = rds32(ic); s; s = rds32(s + 4)) {
        uint32_t e = rds32(s);
        if (e && rds32(e + 8) == item && (!positive || (int32_t)rds32(e + 4) > 0)) return e;
    }
    return 0;
}
static int glist_count(uint32_t head) {
    int n = 0;
    for (uint32_t m = head; m; m = rds32(m + 4))
        if (rds32(m)) n++;
    return n;
}
static uint32_t glist_nth(uint32_t head, int k) {
    for (uint32_t m = head; m; m = rds32(m + 4))
        if (rds32(m) && k-- == 0) return rds32(m);
    return 0;
}
static int base_lists_item(uint32_t owner, uint32_t item) {
    uint32_t b = rds32(owner + 0x20), ct = b ? fme_component(b, "TESContainer") : 0;
    if (!ct) return 0;
    for (uint32_t m = ct + 4; m; m = rds32(m + 4)) {
        uint32_t fc = rds32(m);
        if (fc && rds32(fc + 4) == item) return 1;
    }
    return 0;
}
// The idx-th stack of the item the reference carries: its health, owner and rank. Stacks are the entry's extra
// lists in order. Past them NVSE looks at the base container's own contents, and that code needs both an entry and
// an index to be passed (it reads through null pointers otherwise, a crash on Windows): here that case gives the
// item at its full health, and without them "not found".
static uint32_t token_get(uint32_t owner, uint32_t item, float *health, uint32_t *own, uint32_t *rank, int *idx) {
    if (health) *health = 0;
    if (own) *own = 0;
    if (rank) *rank = 0;
    if (!is_ref(owner) || !item) return 0;
    uint32_t e = inv_entry(owner, item, 1);
    int n = idx ? *idx : 0;
    if (e && rds32(e)) {
        int k = glist_count(rds32(e));
        if (k > n) {
            uint32_t list = glist_nth(rds32(e), n);
            if (list) {
                uint32_t xh = xget(list, XD_HEALTH), xo = xget(list, 0x21), xr = xget(list, 0x23);
                if (health) *health = xh ? rdsf(xh + 0xc) : base_health(item);
                if (xo) {
                    if (own) *own = rds32(xo + 0xc);
                    if (xr && rank) *rank = rds32(xr + 0xc);
                }
                if (idx) *idx += 1;
            }
            return item;
        }
        n -= k;
    }
    if (e && idx && n == 0 && base_lists_item(owner, item)) {
        if (health) *health = base_health(item);
        *idx += 1;
        return item;
    }
    return 0;
}
static uint32_t refs_new_extra(uint8_t type, uint32_t size, uint32_t vtbl) {
    uint32_t x = fx->alloc(size);
    if (!x) return 0;
    memset(fx->g2h(x), 0, size);
    wrs32(x, vtbl);
    wrs8(x + 4, type);
    return x;
}
static void xadd(uint32_t list, uint32_t x) {
    if (list && x) fx->call_this(0x0040ff60u, list, 1, &x);
}
static void xdel(uint32_t list, uint32_t x) {
    uint32_t a[2] = {x, 1};
    fx->call_this(0x00410020u, list, 2, a);
}
// Write through an inventory reference to its backing stack and its per-frame copy.
static int stack_health(uint32_t list, float hp) {
    uint32_t h = xget(list, XD_HEALTH);
    if (!h) {
        h = refs_new_extra(XD_HEALTH, 0x10, 0x010158e4u);
        if (!h)
            return 0;
        xadd(list, h);
    }
    wrsf(h + 12, hp);
    return 1;
}
int fme_item_health(uint32_t ref, float hp, int ratio) {
    InvRef *v = invref_valid(ref);
    if (!v)
        return 0;
    float base = base_health(v->obj);
    if (!(base > 0))
        return 0;
    if (ratio)
        hp *= base;
    if (hp > base)
        hp = base;
    if (v->owner && !v->xlist) {
        // Materialize one stack for an otherwise unmodified inventory item.
        uint32_t e = inv_entry(v->owner, v->obj, 1);
        if (!e)
            return 0;
        uint32_t head = rds32(e), list = fx->alloc(0x20), node = fx->alloc(8);
        if (!list || !node)
            return 0;
        memset(gp(list), 0, 0x20);
        wrs32(list, 0x010143e8u);
        wrs32(node, list);
        wrs32(node + 4, head);
        wrs32(e, node);
        v->xlist = list;
    }
    if (v->xlist && !stack_health(v->xlist, hp))
        return 0;
    return stack_health(ref + 0x44, hp);
}
uint32_t fme_slot_data(uint32_t actor, int slot, float *hp, uint32_t *mods) {
    SlotQ q = {slot, 0, 0};
    each_worn(actor, slot_cb, &q);
    if (!q.obj)
        return 0;
    uint32_t h = xget(q.list, XD_HEALTH), m = xget(q.list, XD_MODFLAGS);
    *hp = h ? rdsf(h + 12) : -1;
    *mods = m ? rds8(m + 12) : 0;
    return q.obj;
}
int fme_restore_slot(uint32_t actor, uint32_t item, float hp, uint32_t mods, int lock, int silent) {
    uint32_t entry = inv_entry(actor, item, 0), list = 0;
    for (uint32_t node = entry ? rds32(entry) : 0; node; node = rds32(node + 4)) {
        uint32_t l = rds32(node);
        if (!l)
            continue;
        uint32_t h = xget(l, XD_HEALTH), m = xget(l, XD_MODFLAGS);
        if ((h ? rdsf(h + 12) : -1) == hp && (m ? rds8(m + 12) : 0u) == mods) {
            list = l;
            break;
        }
    }
    if (!list && (hp != -1 || mods))
        return 0;
    uint32_t q[] = {item, 1, list, 1, lock, !silent};
    fx->call_this(FNV_ACTOR_EQUIP, actor, 6, q);
    return 1;
}

// AddItemHealthPercentOwner: health is a fraction of the item's full health (1 = full, -1 = leave alone)
static uint32_t token_add(uint32_t owner, uint32_t item, int count, float health, uint32_t own, uint32_t rank) {
    if (!is_ref(owner) || !item) return 0;
    uint32_t hf = fme_component(item, "TESHealthForm");
    if (!hf && health != -1.0f) return 0;
    uint32_t sf = fme_component(item, "TESScriptableForm"), script = sf ? rds32(sf + 4) : 0, list = 0;
    if ((health != 1.0f && health != -1.0f && hf) || own || rank || script) {
        list = fx->alloc(0x20);
        if (!list) return 0;
        memset(fx->g2h(list), 0, 0x20);
        wrs32(list, 0x010143e8u);
        if (health != 1.0f && health != -1.0f && hf) {
            uint32_t x = refs_new_extra(XD_HEALTH, 0x10, 0x010158e4u);
            if (x) {
                wrsf(x + 0xc, (float)rds32(hf + 4) * health);
                xadd(list, x);
            }
        }
        if (own) {
            uint32_t x = refs_new_extra(0x21, 0x10, 0x010158b4u);
            if (x) {
                wrs32(x + 0xc, own);
                xadd(list, x);
            }
        }
        if (rank) {
            uint32_t x = refs_new_extra(0x23, 0x10, 0x010158ccu);
            if (x) {
                wrs32(x + 0xc, rank);
                xadd(list, x);
            }
        }
        if (script) {
            uint32_t x = refs_new_extra(0x0d, 0x14, 0x01015914u);
            if (x) {
                wrs32(x + 0xc, script);
                wrs32(x + 0x10, fx->call_this(0x005abf60u, script, 0, NULL));
                xadd(list, x);
            }
        }   // Script::CreateEventList
    }
    uint32_t a[3] = {item, list, (uint32_t)count};
    fx->call_this(rds32(rds32(owner) + 0x190), owner, 3, a);   // TESObjectREFR::AddItem
    return item;
}
// The first stack's health (a raw value here, not a fraction), owner and rank are set. As NVSE's code does it: the
// entry's count becomes the count given (callers pass 1), a health equal to the container's own base health removes
// the health data, and with no stack to change the item is added instead (health then read as a fraction).
static uint32_t token_set_first(uint32_t owner, uint32_t item, int count, float health, uint32_t own, uint32_t rank) {
    if (!is_ref(owner)) return 0;
    if (health == -1.0f && !own && !rank) return 0;
    uint32_t e = inv_entry(owner, item, 1), list = e && rds32(e) ? glist_nth(rds32(e), 0) : 0;
    if (!list) return token_add(owner, item, count, health, own, rank);
    uint32_t chf = fme_component(rds32(owner + 0x20), "TESHealthForm");
    wrs32(e + 4, (uint32_t)count);
    uint32_t xh = xget(list, XD_HEALTH), xc = xget(list, XD_COUNT_), xo = xget(list, 0x21), xr = xget(list, 0x23);
    if (!xh) {
        if (health != -1.0f) {
            xh = refs_new_extra(XD_HEALTH, 0x10, 0x010158e4u);
            if (xh) {
                xadd(list, xh);
                wrsf(xh + 0xc, health);
            }
        }
    } else if (health != -1.0f) {
        if (chf && health == (float)rds32(chf + 4))
            xdel(list, xh);
        else
            wrsf(xh + 0xc, health);
    }
    if (!xo) {
        if (own) {
            xo = refs_new_extra(0x21, 0x10, 0x010158b4u);
            if (xo) {
                xadd(list, xo);
                wrs32(xo + 0xc, own);
            }
        }
    } else if (own)
        wrs32(xo + 0xc, own);
    else
        xdel(list, xo);
    if (!xr) {
        if (rank) {
            xr = refs_new_extra(0x23, 0x10, 0x010158ccu);
            if (xr) {
                xadd(list, xr);
                wrs32(xr + 0xc, rank);
            }
        }
    } else if (rank)
        wrs32(xr + 0xc, rank);
    else
        xdel(list, xr);
    if (xc) wrs16(xc + 0xc, (uint16_t)count);
    return item;
}
static void mark_inventory(uint32_t ref) {
    uint32_t f = 0x08000000u;
    fx->call_this(rds32(rds32(ref) + 0x48), ref, 1, &f);
}
static int token_set(uint32_t owner, uint32_t item, float value, uint32_t ref) {
    if (!is_ref(owner) || !item) return 1;
    float cur_h = -1.0f;
    uint32_t cur_o = 0, cur_r = 0;
    uint32_t f = token_get(owner, item, &cur_h, &cur_o, &cur_r, NULL);
    if (!f) {
        if (!fme_component(item, "TESHealthForm")) return 1;
        f = token_add(owner, item, 1, value, ref, 0);
        mark_inventory(owner);
        if (!f) return 1;
    }
    if (!fme_component(item, "TESHealthForm")) return 1;
    if (value == -1.0f) value = cur_h;
    if (!ref)
        ref = cur_o;
    else
        cur_r = 0;
    token_set_first(owner, item, 1, value, ref, cur_r);
    mark_inventory(owner);
    if (fx->is_console() && ref) fx->console_print("SetTokenValueOrRef: >> %f [%x]", value, FORM_ID(ref));
    return 1;
}
static int c_additemhpowner(const FMECall *c, double *r) {   // item count health owner [rank]
    *r = 0;
    FMEArg a[5] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 5) || !a[0].u) return 1;
    token_add(c->this_obj, a[0].u, (int)num(&a[1]), (float)num(&a[2]), a[3].u,
              a[4].type == FME_PARAM_ABSENT ? 0 : a[4].u);
    return 1;
}
static int c_additemownership(const FMECall *c, double *r) {   // item count owner [rank]
    *r = 0;
    FMEArg a[4] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 4) || !a[0].u) return 1;
    token_add(c->this_obj, a[0].u, (int)num(&a[1]), -1.0f, a[2].u, a[3].type == FME_PARAM_ABSENT ? 0 : a[3].u);
    return 1;
}
static int c_gettokenvalue(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1) || !a[0].u) return 1;
    float v = 0;
    if (token_get(c->this_obj, a[0].u, &v, NULL, NULL, NULL)) {
        *r = v;
        if (fx->is_console()) fx->console_print("GetTokenValue: >> %f", *r);
    }
    return 1;
}
static int c_gettokenref(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!fx->extract_args(c, a, 1) || !a[0].u) return 1;
    uint32_t o = 0;
    token_get(c->this_obj, a[0].u, NULL, &o, NULL, NULL);
    if (o) {
        ret_form(r, o);
        echo_form("TokenReference", r);
    }
    return 1;
}
static int c_settokenvalue(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[2] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 2) || !a[0].u) return 1;
    return token_set(c->this_obj, a[0].u, (float)num(&a[1]), 0);
}
static int c_settokenref(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[2] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 2) || !a[0].u) return 1;
    return token_set(c->this_obj, a[0].u, -1.0f, a[1].u);
}
static int c_settokenvalueref(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[3] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 3) || !a[0].u) return 1;
    return token_set(c->this_obj, a[0].u, (float)num(&a[1]), a[2].u);
}
// GetPaired item actor: the caller carries the item owned by the actor, and the actor carries it owned by the caller
static int c_getpaired(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[2] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 2) || !a[0].u || !a[1].u) return 1;
    uint32_t o = 0;
    int idx = 0, guard = 0;
    while (token_get(c->this_obj, a[0].u, NULL, &o, NULL, &idx) && o != a[1].u && ++guard < 4096)
        ;
    if (o != a[1].u) return 1;
    idx = 0;
    guard = 0;
    o = 0;
    while (token_get(a[1].u, a[0].u, NULL, &o, NULL, &idx) && o != c->this_obj && ++guard < 4096)
        ;
    *r = c->this_obj && o == c->this_obj;
    return 1;
}
// EquipItem2 item [noUnequip] [noMessage, default 1]: armour, books, weapons, ammunition and ingestibles only; the
// whole stack for ammunition and for thrown/placed weapons (weapon type above 9), else one.
static int c_equipitem2(const FMECall *c, double *r) {
    FMEArg a[3] = {{0}};
    fme_args_any_form = 1;
    if (!c->this_obj || !fx->extract_args(c, a, 3) || !a[0].u) return 1;
    uint32_t actor = c->this_obj, item = a[0].u;
    if (FORM_TYPE(actor) != 0x3b && FORM_TYPE(actor) != 0x3c) return 1;
    uint8_t t = FORM_TYPE(item);
    if (t != 0x18 && t != 0x19 && t != 0x28 && t != 0x29 && t != 0x2f) return 1;
    uint32_t e = inv_entry(actor, item, 0);
    if (!e) return 1;
    uint32_t n = 1;
    if ((t == 0x28 && rds8(item + 0xf4) > 9) || t == 0x29) n = rds32(e + 4);
    uint32_t list = rds32(e) ? glist_nth(rds32(e), 0) : 0;
    uint32_t q[6] = {item,
                     n,
                     list,
                     1,
                     a[1].type != FME_PARAM_ABSENT && a[1].u != 0,
                     a[2].type == FME_PARAM_ABSENT ? 1 : a[2].u != 0};
    fx->call_this(FNV_ACTOR_EQUIP, actor, 6, q);
    return 1;
}
// whether a C++ object is of the class with that RTTI type descriptor (or derives from it)
static int rtti_is(uint32_t obj, uint32_t td) {
    uint32_t vt = obj ? rds32(obj) : 0;
    if (vt < 0x00fd0000u || vt > 0x01200000u) return 0;
    uint32_t col = rds32(vt - 4);
    if (col < 0x00fd0000u || col > 0x01300000u) return 0;
    uint32_t h = rds32(col + 0x10);
    if (h < 0x00fd0000u || h > 0x01300000u) return 0;
    uint32_t n = rds32(h + 8), arr = rds32(h + 0xc);
    for (uint32_t i = 0; i < n && i < 32; i++) {
        uint32_t b = rds32(arr + 4 * i);
        if (b && rds32(b) == td) return 1;
    }
    return 0;
}
// HasEffectShader shader: how many shader effects of that kind are playing on the calling reference
static int c_haseffectshader(const FMECall *c, double *r) {
    *r = 0;
    FMEArg a[1] = {{0}};
    if (!c->this_obj || !fx->extract_args(c, a, 1) || !a[0].u) return 1;
    int n = 0;
    for (uint32_t m = 0x011e0e80u + 0x60; m; m = rds32(m + 4)) {
        uint32_t e = rds32(m);
        if (e && rtti_is(e, 0x011a12c4u) && rds32(e + 0x1c) == c->this_obj && rds32(e + 0x30) == a[0].u) n++;
    }
    *r = n;
    return 1;
}
// EvaluateInventory: the calling character re-chooses what to wear from what it carries
static int c_evaluateinventory(const FMECall *c, double *r) {
    uint32_t o = c->this_obj;
    if (!o || (FORM_TYPE(o) != 0x3b && FORM_TYPE(o) != 0x3c)) return 1;
    if (!(fx->call_this(rds32(rds32(o) + 0x218), o, 0, NULL) & 0xff)) return 1;   // IsCharacter
    uint32_t bip = fx->call_this(rds32(rds32(o) + 0x1e8), o, 0, NULL), q[3] = {o, bip, 1};
    fx->call_this(0x00606540u, rds32(o + 0x20), 3, q);
    return 1;
}

// GetSoldItemInvRef: inside an OnSell handler (fme_expr.c), an inventory reference for the item being sold: the
// seller's first stack of it. Nothing outside one.
static int c_getsolditeminvref(const FMECall *c, double *r) {
    (void)c;
    extern uint32_t fme_sold_item, fme_sold_seller;
    *r = 0;
    uint32_t id = 0;
    if (fme_sold_item && fme_sold_seller && fme_inv_refs_for_item(fme_sold_seller, fme_sold_item, &id, 1) > 0)
        memcpy(r, &id, 4);
    return 1;
}
// ---- JIP LN's item commands: EquipItemAlt, UnequipItemAlt, DropAlt, DropMeAlt, RemoveMeIRAlt, RemoveItemTarget,
// MoveToContainer, CastImmediate. Behaviour follows JIP's source as read (stacks are taken in the order the inventory
// record lists them, equipped and quest items included, nothing deferred); the code is this port's own. fme_jip.c
// registers them.
// TESObjectREFR::RemoveItem (virtual 0x5f): item, extra list, count, keep owner, drop, destination, 0, 0, 1, 0
#define FNV_REFR_REMOVE_ITEM 0x17c
#define FNV_XLIST_REMOVE_TYPE 0x00410140u   // BaseExtraList::RemoveByType(type) (thiscall)
#define FNV_MARK_PICKED_UP 0x00572230u      // TESObjectREFR::MarkAsPickedUp (thiscall)
#define FNV_ADD_REF_ITEM 0x00574b30u        // TESObjectREFR::AddReferenceItem(ref, 1, 0, 0) (thiscall, container)
#define FNV_PLAYER_PICK_UP 0x00953ff0u      // PlayerCharacter::PickUpObject(ref, 1, 0) (thiscall)
#define FNV_CAST_MAGIC_ITEM 0x00815740u     // MagicCaster::CastMagicItem(item, bool, target, float, bool) (thiscall)
#define FNV_PLAYER_REF 0x011dea3cu
enum { XD_OWNERSHIP = 0x21, FT_BOOK = 25, FT_ALCH = 47, FT_SPEL = 20, MAX_STACKS = 256 };
static int jip_carried(uint32_t f) {   // an object that can be in an inventory
    if (!f) return 0;
    switch (FORM_TYPE(f)) {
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
    case 0x1e: return (rds32(f + 0xa8) & 2) != 0;   // a light that can be carried
    default: return 0;
    }
}
static int jip_is_actor(uint32_t f) {
    return f && (FORM_TYPE(f) == 0x3b || FORM_TYPE(f) == 0x3c);
}
static uint32_t base_container(uint32_t ref) {
    uint32_t b = is_ref(ref) ? rds32(ref + 0x20) : 0;
    return b ? fme_component(b, "TESContainer") : 0;
}
// how many of an item the reference holds: its base container's count and the inventory record's change to it
static int item_total(uint32_t owner, uint32_t item) {
    int n = 0;
    uint32_t ct = base_container(owner);
    for (uint32_t m = ct ? ct + 4 : 0; m; m = rds32(m + 4)) {
        uint32_t fc = rds32(m);
        if (fc && rds32(fc + 4) == item) n += (int32_t)rds32(fc);
    }
    uint32_t e = inv_entry(owner, item, 0);
    if (e) n += (int32_t)rds32(e + 4);
    return n;
}
static void remove_item(uint32_t owner, uint32_t item, uint32_t list, int count, int keep_owner, int drop,
                        uint32_t dest) {
    uint32_t a[10] = {item, list, (uint32_t)count, (uint32_t)keep_owner, (uint32_t)drop, dest, 0, 0, 1, 0};
    fx->call_this(rds32(rds32(owner) + FNV_REFR_REMOVE_ITEM), owner, 10, a);
}
// one at a time for armour and for weapons that are not thrown or placed (their stacks keep a health each)
static int jip_stacked(uint32_t item) {
    return FORM_TYPE(item) != FT_ARMO && (FORM_TYPE(item) != FT_WEAP || rds8(item + 0xf4) > 9);
}
// The item's stacks leave the owner, up to max (0: all): each extra-data list in order with its own count, then what
// is left without extra data. dest is the container they go to (0: none); drop puts them in the world.
// per_unit: what jip_stacked says is not stacked leaves one at a time (DropAlt).
static void remove_stacks(uint32_t owner, uint32_t item, int max, int keep_owner, int drop, uint32_t dest,
                          int per_unit) {
    int total = item_total(owner, item);
    if (total < 1) return;
    if (max > 0 && max < total) total = max;
    int one_call = !per_unit || jip_stacked(item);
    uint32_t e = inv_entry(owner, item, 0), lists[MAX_STACKS];
    int counts[MAX_STACKS], nl = 0;
    for (uint32_t m = e ? rds32(e) : 0; m && nl < MAX_STACKS; m = rds32(m + 4)) {   // before any of them leaves
        uint32_t list = rds32(m);
        if (!list) continue;
        uint32_t xc = xget(list, XD_COUNT_);
        int k = xc ? (int16_t)rds16(xc + 0xc) : 1;
        lists[nl] = list;
        counts[nl++] = k < 1 ? 1 : k;
    }
    for (int i = 0; i < nl && total > 0; i++) {
        int k = counts[i] < total ? counts[i] : total;
        if (one_call)
            remove_item(owner, item, lists[i], k, keep_owner, drop, dest);
        else
            for (int j = 0; j < k; j++)
                remove_item(owner, item, lists[i], 1, keep_owner, drop, dest);
        total -= k;
    }
    while (total > 0) {
        int k = total > 0x7fff ? 0x7fff : total;
        remove_item(owner, item, 0, k, keep_owner, drop, dest);
        total -= k;
    }
}
// each item of a form list (and of lists in it), or the one form
static void each_item(uint32_t form, void (*f)(uint32_t item, void *x), void *x, int depth) {
    if (!form || depth > 8) return;
    if (FORM_TYPE(form) != FT_FLST_) {
        if (jip_carried(form)) f(form, x);
        return;
    }
    for (uint32_t n = form + 0x18; n; n = rds32(n + 4))
        each_item(rds32(n), f, x, depth + 1);
}
typedef struct {
    uint32_t owner, dest;
    int max, keep_owner, drop, per_unit;
} RemoveJob;
static void remove_job(uint32_t item, void *x) {
    RemoveJob *j = x;
    remove_stacks(j->owner, item, j->max, j->keep_owner, j->drop, j->dest, j->per_unit);
}
// "<item name> <message>." in the corner, the game's own words for it: sEquipItemOnPlayer / sUnequipItemOnPlayer
void fme_corner_message_ex(const char *text, const char *icon, const char *sound, float secs);
const char *fme_form_name(uint32_t f);
static void item_message(uint32_t item, uint32_t text_global) {
    const char *name = fme_form_name(item);
    uint32_t p = rds32(text_global);   // a GameSetting's text (its name follows at +4)
    if (!name || !*name || !p) return;
    char msg[512];
    snprintf(msg, sizeof msg, "%s %s.", name, (const char *)fx->g2h(p));
    if (getenv("FME_ECHO_LOG")) fx->log("item message: %s", msg);
    fme_corner_message_ex(msg, "", "", 2.0f);
}

// EquipItemAlt item [noUnequip] [noMessage, default 1]: the first stack of the item; the whole stack for ammunition and
// for thrown and placed weapons, else one
int fme_jip_equipitemalt(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[3] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 3) || !jip_is_actor(c->this_obj) || !a[0].u) return 1;
    uint32_t actor = c->this_obj, item = a[0].u;
    uint8_t t = FORM_TYPE(item);
    if (t != FT_ARMO && t != FT_BOOK && t != FT_ALCH && t != FT_AMMO_ && t != FT_WEAP) return 1;
    uint32_t e = inv_entry(actor, item, 0);
    if (!e) return 1;
    uint32_t n = 1;
    if (t == FT_AMMO_ || (t == FT_WEAP && rds8(item + 0xf4) > 9)) n = (uint32_t)item_total(actor, item);
    if ((int32_t)n < 1) return 1;
    int no_unequip = a[1].type != FME_PARAM_ABSENT && a[1].u, no_message = a[2].type == FME_PARAM_ABSENT || a[2].u;
    uint32_t q[6] = {item, n, rds32(e) ? glist_nth(rds32(e), 0) : 0, 1, (uint32_t)no_unequip, 1};
    fx->call_this(FNV_ACTOR_EQUIP, actor, 6, q);
    if (!no_message) item_message(item, 0x011d2a10u);
    return 1;
}
// UnequipItemAlt item [noEquip] [noMessage, default 1]: weapons and armour, the stack that is worn
int fme_jip_unequipitemalt(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[3] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, 3) || !jip_is_actor(c->this_obj) || !a[0].u) return 1;
    uint32_t actor = c->this_obj, item = a[0].u;
    if (FORM_TYPE(item) != FT_WEAP && FORM_TYPE(item) != FT_ARMO) return 1;
    uint32_t e = inv_entry(actor, item, 0), worn = 0;
    for (uint32_t m = e ? rds32(e) : 0; m && !worn; m = rds32(m + 4)) {
        uint32_t list = rds32(m);
        if (list && (xget(list, XD_WORN) || xget(list, XD_WORNLEFT))) worn = list;
    }
    if (!worn) return 1;
    int no_equip = a[1].type != FME_PARAM_ABSENT && a[1].u, no_message = a[2].type == FME_PARAM_ABSENT || a[2].u;
    uint32_t q[6] = {item, 1, worn, 1, (uint32_t)no_equip, 1};
    fx->call_this(FNV_ACTOR_UNEQUIP, actor, 6, q);
    if (!no_message) item_message(item, 0x011d4250u);
    return 1;
}
// DropAlt item-or-list [count, 0: all] [clearOwner]: into the world at the caller's feet
int fme_jip_dropalt(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[3] = {{0}};
    uint32_t owner = c->this_obj;
    if (!fx->extract_args(c, a, 3) || !base_container(owner) || !inv(owner)) return 1;
    RemoveJob j = {owner, 0, a[1].type != FME_PARAM_ABSENT ? (int32_t)a[1].u : 0,
                   !(a[2].type != FME_PARAM_ABSENT && a[2].u), 1, 1};
    each_item(a[0].u, remove_job, &j, 0);
    return 1;
}
// RemoveItemTarget item-or-list container [count, 0: all] [clearOwner]: into the container, each stack as it is
int fme_jip_removeitemtarget(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[4] = {{0}};
    uint32_t owner = c->this_obj;
    if (!fx->extract_args(c, a, 4) || !base_container(owner) || !is_ref(a[1].u)) return 1;
    RemoveJob j = {owner, a[1].u, a[2].type != FME_PARAM_ABSENT ? (int32_t)a[2].u : 0,
                   !(a[3].type != FME_PARAM_ABSENT && a[3].u), 0, 0};
    each_item(a[0].u, remove_job, &j, 0);
    return 1;
}
// DropMeAlt [count, 0: all] [clearOwner] on an inventory reference: its stack into the world
int fme_jip_dropmealt(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[2] = {{0}};
    InvRef *v = c->this_obj ? invref_valid(c->this_obj) : NULL;
    if (!v || !is_ref(v->owner) || !fx->extract_args(c, a, 2) || v->count < 1) return 1;
    int n = a[0].type != FME_PARAM_ABSENT ? (int32_t)a[0].u : 0, keep = !(a[1].type != FME_PARAM_ABSENT && a[1].u);
    if (n < 1 || n > v->count) n = v->count;
    if (jip_stacked(v->obj))
        remove_item(v->owner, v->obj, v->xlist, n, keep, 1, 0);
    else
        for (int i = 0; i < n; i++)
            remove_item(v->owner, v->obj, v->xlist, 1, keep, 1, 0);
    v->owner = 0;   // used up, as JIP marks it removed
    return 1;
}
// RemoveMeIRAlt [count, 0: all] [clearOwner] [container] on an inventory reference: at once, into the container or gone
int fme_jip_removemeiralt(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[3] = {{0}};
    InvRef *v = c->this_obj ? invref_valid(c->this_obj) : NULL;
    if (!v || !is_ref(v->owner) || !fx->extract_args(c, a, 3) || v->count < 1) return 1;
    int n = a[0].type != FME_PARAM_ABSENT ? (int32_t)a[0].u : 0, keep = !(a[1].type != FME_PARAM_ABSENT && a[1].u);
    if (n < 1 || n > v->count) n = v->count;
    remove_item(v->owner, v->obj, v->xlist, n, keep, 0, a[2].type != FME_PARAM_ABSENT ? a[2].u : 0);
    v->owner = 0;
    return 1;
}
// AddItemAlt item [count=1] [condition=100] [equipItem=0] [noMessage=1] (JIP): adds an item or every item in a
// form list to a container/actor, optionally setting condition (0..100%), equipping, and suppressing UI messages.
static void add_item_alt_one(uint32_t owner, uint32_t item, int count, float cond_frac, int equip) {
    if (!item || count <= 0) return;
    float hf = fme_component(item, "TESHealthForm") ? cond_frac : -1.0f;
    token_add(owner, item, count, hf, 0, 0);
    if (equip && jip_is_actor(owner)) {
        uint32_t eq[6] = {item, 1, 0, 1, 0, 1};
        fx->call_this(0x0088c650u, owner, 6, eq);   // Actor::EquipItem
    }
}
int fme_jip_additemalt(const FMECall *c, double *r) {
    extern int fme_mute_ui;
    fx = fme_api();
    *r = 0;
    FMEArg a[5] = {{0}};
    uint32_t owner = c->this_obj;
    if (!fx->extract_args(c, a, 5) || !is_ref(owner) || !a[0].u) return 1;
    int count = a[1].type != FME_PARAM_ABSENT ? (int)a[1].u : 1;
    float cond = a[2].type != FME_PARAM_ABSENT ? a[2].f : 100.0f;
    if (cond < 0.0f) cond = 0.0f;
    if (cond > 100.0f) cond = 100.0f;
    float cond_frac = cond / 100.0f;
    int equip = a[3].type != FME_PARAM_ABSENT && a[3].u != 0;
    int silent = a[4].type != FME_PARAM_ABSENT ? (a[4].u != 0) : 1;
    int prev_mute = fme_mute_ui;
    if (silent) fme_mute_ui = 1;
    if (FORM_TYPE(a[0].u) == FT_FLST_) {
        for (uint32_t node = a[0].u + 0x18; node; node = rds32(node + 4)) {
            uint32_t it = rds32(node);
            if (it) add_item_alt_one(owner, it, count, cond_frac, equip);
        }
    } else {
        add_item_alt_one(owner, a[0].u, count, cond_frac, equip);
    }
    fme_mute_ui = prev_mute;
    *r = 1;
    return 1;
}
// MoveToContainer container [clearOwner] on an item lying in the world: picked up into the container. JIP then
// deletes a reference the game made at run time; here the game's own pick-up handling is left to do that.
int fme_jip_movetocontainer(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[2] = {{0}};
    uint32_t item = c->this_obj;
    if (!fx->extract_args(c, a, 2) || !is_ref(item) || invref_of(item) || !jip_carried(rds32(item + 0x20))) return 1;
    uint32_t dest = a[0].u;
    if (!is_ref(dest) || !base_container(dest)) return 1;
    if (a[1].type != FME_PARAM_ABSENT && a[1].u) {
        uint32_t t = XD_OWNERSHIP;
        fx->call_this(FNV_XLIST_REMOVE_TYPE, item + 0x44, 1, &t);
    }
    if (dest == rds32(FNV_PLAYER_REF)) {
        uint32_t q[3] = {item, 1, 0};
        fx->call_this(FNV_PLAYER_PICK_UP, dest, 3, q);
    } else {
        fx->call_this(FNV_MARK_PICKED_UP, item, 0, NULL);
        uint32_t q[4] = {item, 1, 0, 0};
        fx->call_this(FNV_ADD_REF_ITEM, dest, 4, q);
    }
    return 1;
}
// CastImmediate magicItem [caster, default the target] on an actor with its 3D loaded: the spell takes effect now,
// without a casting animation. Abilities (spell type 4) are refused, as in JIP. The game's reader hands a magic item
// parameter over as the object's MagicItem part, which CastMagicItem takes as it is; the form it belongs to is found
// from its vtable's RTTI (the complete object locator's offset of that part).
static uint32_t magic_item_form(uint32_t mi) {
    uint32_t vt = rds32(mi), col = vt >= 0x00fd0000u && vt < 0x01200000u ? rds32(vt - 4) : 0;
    if (col < 0x00fd0000u || col > 0x01300000u) return 0;
    return mi - rds32(col + 4);
}
int fme_jip_castimmediate(const FMECall *c, double *r) {
    fx = fme_api();
    *r = 0;
    FMEArg a[2] = {{0}};
    uint32_t target = c->this_obj;
    if (!fx->extract_args(c, a, 2) || !jip_is_actor(target) || !a[0].u) return 1;
    uint32_t rs = rds32(target + 0x64);
    if (!rs || !rds32(rs + 0x14)) return 1;
    uint32_t mi = a[0].u, form = magic_item_form(mi);
    if (form && FORM_TYPE(form) == FT_SPEL && rds32(form + 0x34) == 4) return 1;
    uint32_t caster = a[1].type != FME_PARAM_ABSENT && a[1].u ? a[1].u : target;
    if (!jip_is_actor(caster)) return 1;
    float one = 1.0f;
    uint32_t fone;
    memcpy(&fone, &one, 4);
    uint32_t q[5] = {mi, 0, target + 0x94, fone, 0};
    if (getenv("FME_ECHO_LOG"))
        fx->log("CastImmediate: %08X (form %08X) from %08X on %08X", mi, form ? FORM_ID(form) : 0, FORM_ID(caster),
                FORM_ID(target));
    fx->call_this(FNV_CAST_MAGIC_ITEM, caster + 0x88, 5, q);
    return 1;
}

FMEExecute nvse_refs_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"GetEquippedObject", c_equipped},
        {"GetEquippedCurrentHealth", c_equipped_health},
        {"SetEquippedCurrentHealth", c_set_equipped_health},
        {"IsEquipped", c_ir_isequipped},
        {"SetEquippedWeaponModFlags", c_set_equipped_modflags},
        {"GetPlayerCurrentAmmoRounds", c_player_ammo_rounds},
        {"SetPlayerCurrentAmmoRounds", c_set_player_ammo_rounds},
        {"TempCloneForm", c_tempcloneform},
        {"IsInventoryRef", c_isinventoryref},
        {"CreateTempRef", c_createtempref},
        {"GetFirstRefForItem", c_firstrefforitem},
        {"GetNextRefForItem", c_nextrefforitem},
        {"RemoveMeIR", c_removemeir},
        {"CopyIR", c_copyir},
        {"CopyIRAlt", c_copyiralt},
        {"EquipMe", c_equipme},
        {"UnequipMe", c_unequipme},
        {"GetEquippedWeaponModFlags", c_equipped_modflags},
        {"GetNumItems", c_numitems},
        {"GetInventoryObject", c_invobject},
        {"AddItemHealthPercentOwner", c_additemhpowner},
        {"AddItemOwnership", c_additemownership},
        {"GetTokenValue", c_gettokenvalue},
        {"GetTokenRef", c_gettokenref},
        {"SetTokenValue", c_settokenvalue},
        {"SetTokenRef", c_settokenref},
        {"SetTokenValueAndRef", c_settokenvalueref},
        {"GetPaired", c_getpaired},
        {"EquipItem2", c_equipitem2},
        {"GetSoldItemInvRef", c_getsolditeminvref},
        {"HasEffectShader", c_haseffectshader},
        {"EvaluateInventory", c_evaluateinventory},
        {"GetCurrentHealth", c_curhealth},
        {"SetCurrentHealth", c_set_curhealth},
        {"GetLinkedDoor", c_linkeddoor},
        {"GetTeleportCell", c_teleportcell},
        {"IsLoadDoor", c_isloaddoor},
        {"GetDoorTeleportX", c_door_x},
        {"GetDoorTeleportY", c_door_y},
        {"GetDoorTeleportZ", c_door_z},
        {"GetDoorTeleportRot", c_door_rot},
        {"HasAmmoEquipped", c_hasammo},
        {"IsEquippedAmmoInList", c_ammoinlist},
        {"GetEquippedWeaponCanUseAmmo", c_eqcanuse},
        {"GetEquippedWeaponUsesAmmoList", c_equsesl},
        {"GetWeaponCanUseAmmo", c_canuse},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
