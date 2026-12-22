// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible commands on form data: item components (value, weight, health, damage...), weapons and ammo.
// Layouts from the fnv_decomp headers (TESObjectWEAP data at +0xf4, its components from TESBoundObject's size up).
// Getters take an optional form; without one they read the calling reference's base object. Setters take the value
// first, then the optional form. Values are changed on the base form, as on Windows (not saved in the save game).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_ARMO = 24, FT_WEAP = 40, FT_AMMO = 41, FT_REFR = 58, FT_LAST_REF = 64 };

// ---- RTTI: a form's component (TESValueForm...) through the game's own __RTDynamicCast ----
#define FNV_RTDYNAMICCAST 0x00ec43fbu
static uint32_t
type_descriptor(const char *cls) {   // ".?AV<cls>@@" in the image's data; the descriptor is 8 bytes before
    char want[96];
    int n = snprintf(want, sizeof want, ".?AV%s@@", cls);
    for (uint32_t a = 0x01000000; a < 0x01300000 - (uint32_t)n; a += 4)
        if (rds8(a) == '.' && !memcmp(gp(a), want, (size_t)n + 1)) return a - 8;
    return 0;
}
static uint32_t td_form;
typedef struct {
    const char *cls;
    uint32_t td;
} Comp;
static Comp comps[] = {
    {"TESValueForm"}, {"TESWeightForm"},      {"TESHealthForm"}, {"TESAttackDamageForm"}, {"BGSRepairItemList"},
    {"BGSEquipType"}, {"TESEnchantableForm"}, {"BGSAmmoForm"},   {"BGSClipRoundsForm"},   {"TESFullName"},
};
enum { C_VALUE, C_WEIGHT, C_HEALTH, C_DAMAGE, C_REPAIR, C_EQUIP, C_ENCH, C_AMMO, C_CLIP, C_NAME };
static uint32_t component(uint32_t form, int c) {
    if (!form) return 0;
    if (!td_form) td_form = type_descriptor("TESForm");
    if (!comps[c].td) comps[c].td = type_descriptor(comps[c].cls);
    if (!td_form || !comps[c].td) return 0;
    uint32_t a[5] = {form, 0, td_form, comps[c].td, 0};
    return fx->call(FNV_RTDYNAMICCAST, 5, a);
}

extern int fme_args_any_form;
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
static int is_form_param(uint32_t t) {
    return t != FME_PARAM_STRING && t != FME_PARAM_INT && t != FME_PARAM_FLOAT && t != FME_PARAM_AXIS &&
           t != FME_PARAM_ACTOR_VALUE;
}

// the target form: the last form argument if given, else the calling reference's base object
static uint32_t target(const FMECall *c, const FMEArg *a, int n) {
    for (int i = n - 1; i >= 0; i--)
        if (is_form_param(a[i].type) && a[i].u) return is_ref(a[i].u) ? rds32(a[i].u + 0x20) : a[i].u;
    return is_ref(c->this_obj) ? rds32(c->this_obj + 0x20) : 0;
}

// ---- fields: one entry serves a Get and a Set command ----
enum { K_F32, K_U8, K_S8, K_U16, K_U32, K_FORM, K_FLAG8, K_FLAG32 };
typedef struct {
    const char *name;
    int comp;
    uint32_t off;
    int kind;
    uint32_t mask;
    int ftype;
} Field;
#define W(n, off, k) {n, -1, off, k, 0, FT_WEAP}
static const Field fields[] = {
    // components any item may have
    {"Weight", C_WEIGHT, 4, K_F32},
    {"Value", C_VALUE, 4, K_U32},
    {"BaseItemValue", C_VALUE, 4, K_U32},
    {"Health", C_HEALTH, 4, K_U32},
    {"AttackDamage", C_DAMAGE, 4, K_U16},
    {"RepairList", C_REPAIR, 4, K_FORM},
    {"EquipType", C_EQUIP, 4, K_U32},
    {"ObjectEffect", C_ENCH, 4, K_FORM},
    {"WeaponAmmo", C_AMMO, 4, K_FORM},
    {"WeaponClipRounds", C_CLIP, 4, K_U8},
    // TESObjectWEAP: WeaponProperties at +0xf4, WeaponCriticalData at +0x1c0
    W("WeaponType", 0xf4, K_U8),
    W("WeaponAnimMult", 0xf8, K_F32),
    W("WeaponReach", 0xfc, K_F32),
    W("WeaponFlags1", 0x100, K_U8),
    W("WeaponHandGrip", 0x101, K_U8),
    W("WeaponAmmoUse", 0x102, K_U8),
    W("WeaponReloadAnim", 0x103, K_U8),
    W("WeaponMinSpread", 0x104, K_F32),
    W("WeaponSpread", 0x108, K_F32),
    W("WeaponSightFOV", 0x110, K_F32),
    W("WeaponProjectile", 0x118, K_FORM),
    W("WeaponBaseVATSChance", 0x11c, K_U8),
    W("WeaponAttackAnimation", 0x11d, K_U8),
    W("WeaponNumProjectiles", 0x11e, K_U8),
    W("WeaponMinRange", 0x120, K_F32),
    W("WeaponMaxRange", 0x124, K_F32),
    W("WeaponFlags2", 0x12c, K_U32),
    W("WeaponAnimAttackMult", 0x130, K_F32),
    W("WeaponFireRate", 0x134, K_F32),
    W("WeaponActionPoints", 0x138, K_F32),
    W("WeaponRumbleLeftMotor", 0x13c, K_F32),
    W("WeaponRumbleRightMotor", 0x140, K_F32),
    W("WeaponRumbleDuration", 0x144, K_F32),
    W("WeaponAnimShotsPerSec", 0x14c, K_F32),
    W("WeaponAnimReloadTime", 0x150, K_F32),
    W("WeaponAnimJamTime", 0x154, K_F32),
    W("WeaponAimArc", 0x158, K_F32),
    W("WeaponSkill", 0x15c, K_U32),
    W("WeaponRumbleWavelength", 0x164, K_F32),
    W("WeaponLimbDamageMult", 0x168, K_F32),
    W("WeaponResistType", 0x16c, K_U32),
    W("WeaponSightUsage", 0x170, K_F32),
    W("WeaponFireDelayMin", 0x174, K_F32),
    W("WeaponFireDelayMax", 0x178, K_F32),
    W("WeaponRequiredStrength", 0x19c, K_U32),
    W("WeaponRegenRate", 0x1a4, K_F32),
    W("WeaponRequiredSkill", 0x1bc, K_U32),
    W("WeaponCritDamage", 0x1c0, K_U16),
    W("WeaponCritChance", 0x1c4, K_F32),
    W("WeaponCritEffect", 0x1cc, K_FORM),
    {"WeaponIsAutomatic", -1, 0x100, K_FLAG8, 0x02, FT_WEAP},
    {"WeaponHasScope", -1, 0x100, K_FLAG8, 0x04, FT_WEAP},
    {"WeaponLongBursts", -1, 0x12c, K_FLAG32, 0x800, FT_WEAP},
    // TESAmmo: speed at +0xa8; the projectile data at +0xb0 (casing, consumed percentage)
    {"AmmoSpeed", -1, 0xa8, K_F32, 0, FT_AMMO},
    {"AmmoCasing", -1, 0xbc, K_FORM, 0, FT_AMMO},
    {"AmmoConsumedPercent", -1, 0xc0, K_F32, 0, FT_AMMO},
};
#define NFIELDS (int)(sizeof fields / sizeof fields[0])

static const Field *by_op[0x8000];   // opcode -> field
static uint8_t is_set_op[0x8000 / 8];

static uint32_t field_addr(const Field *f, uint32_t form) {
    if (!form) return 0;
    if (f->comp >= 0) {
        uint32_t c = component(form, f->comp);
        return c ? c + f->off : 0;
    }
    return FORM_TYPE(form) == f->ftype ? form + f->off : 0;
}

static int c_field(const FMECall *c, double *r) {
    const Field *f = by_op[c->opcode & 0x7fff];
    *r = 0;
    if (!f) return 1;
    int set = (is_set_op[c->opcode >> 3] >> (c->opcode & 7)) & 1;
    FMEArg a[4] = {0};
    int n = nvse_param_count(c->opcode);
    if (n > 4) n = 4;
    if (n && !fx->extract_args(c, a, n)) return 1;
    // SetBaseItemValue takes the form first and the value second; every other setter the value first
    if (set && n == 2 && is_form_param(a[0].type) && (a[1].type == FME_PARAM_INT || a[1].type == FME_PARAM_FLOAT)) {
        FMEArg t = a[0];
        a[0] = a[1];
        a[1] = t;
    }
    uint32_t p = field_addr(f, target(c, set ? a + 1 : a, set ? n - 1 : n));
    {
        extern int fme_trace_gate;
        if (fme_trace_gate && c->opcode == 0x1410 && getenv("FME_TRACE_VAR"))
            fx->log("trace: GetWeaponType this %08X arg %08X type %d n %d -> field %08X value %d", c->this_obj, a[0].u,
                    a[0].type, n, p, p ? rds8(p) : -1);
    }
    if (!p) return 1;
    if (!set) {
        switch (f->kind) {
        case K_F32: *r = rdsf(p); break;
        case K_U8: *r = rds8(p); break;
        case K_S8: *r = (int8_t)rds8(p); break;
        case K_U16: *r = rds16(p); break;
        case K_U32: *r = rds32(p); break;
        case K_FORM: ret_form(r, rds32(p)); break;
        case K_FLAG8: *r = (rds8(p) & f->mask) != 0; break;
        case K_FLAG32: *r = (rds32(p) & f->mask) != 0; break;
        }
        if (fx->is_console()) {
            if (f->kind == K_FORM) {
                uint32_t id;
                memcpy(&id, r, 4);
                fx->console_print("%s >> %08X", f->name, id);
            } else
                fx->console_print("%s >> %g", f->name, *r);
        }
        return 1;
    }
    double v = num(&a[0]);
    switch (f->kind) {
    case K_F32: wrsf(p, (float)v); break;
    case K_U8:
    case K_S8: wrs8(p, (uint8_t)(int)v); break;
    case K_U16: wrs16(p, (uint16_t)(int)v); break;
    case K_U32: wrs32(p, (uint32_t)(int64_t)v); break;
    case K_FORM: wrs32(p, a[0].u); break;   // a form argument: TESForm*
    case K_FLAG8: wrs8(p, v != 0 ? rds8(p) | f->mask : rds8(p) & ~f->mask); break;
    case K_FLAG32: wrs32(p, v != 0 ? rds32(p) | f->mask : rds32(p) & ~f->mask); break;
    }
    return 1;
}

// GetWeaponItemMod / GetWeaponItemModEffect / Value1 / Value2 (which: 1-3), on a weapon
static int item_mod(const FMECall *c, double *r, uint32_t base, int kind) {
    FMEArg a[2] = {0};
    *r = 0;
    if (!fx->extract_args(c, a, nvse_param_count(c->opcode) > 2 ? 2 : nvse_param_count(c->opcode))) return 1;
    int which = (int)num(&a[0]);
    uint32_t w = target(c, a + 1, 1);
    if (which < 1 || which > 3 || !w || FORM_TYPE(w) != FT_WEAP) return 1;
    uint32_t p = w + base + 4u * (uint32_t)(which - 1);
    if (kind == K_FORM)
        ret_form(r, rds32(p));
    else if (kind == K_U32)
        *r = rds32(p);
    else
        *r = rdsf(p);
    return 1;
}
static int c_itemmod(const FMECall *c, double *r) {
    return item_mod(c, r, 0x350, K_FORM);
}
static int c_itemmod_effect(const FMECall *c, double *r) {
    return item_mod(c, r, 0x180, K_U32);
}
static int c_itemmod_v1(const FMECall *c, double *r) {
    return item_mod(c, r, 0x18c, K_F32);
}
static int c_itemmod_v2(const FMECall *c, double *r) {
    return item_mod(c, r, 0x1ac, K_F32);
}

// any component by class name, for the other command files
uint32_t fme_component(uint32_t form, const char *cls) {
    static struct {
        char cls[48];
        uint32_t td;
    } cache[32];
    static int n;
    if (!fx) fx = fme_api();
    if (!form) return 0;
    if (!td_form) td_form = type_descriptor("TESForm");
    uint32_t td = 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(cache[i].cls, cls)) td = cache[i].td;
    if (!td && n < 32) {
        td = type_descriptor(cls);
        snprintf(cache[n].cls, sizeof cache[n].cls, "%s", cls);
        cache[n++].td = td;
    }
    if (!td || !td_form) return 0;
    uint32_t a[5] = {form, 0, td_form, td, 0};
    return fx->call(FNV_RTDYNAMICCAST, 5, a);
}

// ---- batch 3: armor, actor bases (NPC/creature), factions, hair and eyes ----
// Layouts checked against memory dumps of FalloutNV.esm forms (FMEDump) next to their ESM records:
// TESObjectARMO: TESBipedModelForm part mask +0x74, flags +0x78; AR (u16) +0x178, DT (float) +0x17c.
// TESNPC: TESActorBaseData at +0x30 (flags +0x34, factions list +0x5c), TESAIForm packages +0xa8, TESRaceForm race
// +0x110, class +0x130, hair +0x1b8, hair length +0x1bc, eyes +0x1c0, hair colour +0x1d8, height +0x1f4, weight +0x1f8.
// TESFaction: ranks list +0x3c. TESHair flags +0x48, TESEyes flags +0x30.
enum { FT_HAIR = 10, FT_EYES = 11, FT_FACT = 8, FT_NPC = 42 };
static uint32_t base_of(const FMECall *c,
                        uint32_t arg) {   // a form argument (references -> base), else the caller's base
    uint32_t f = arg ? arg : c->this_obj;
    return is_ref(f) ? rds32(f + 0x20) : f;
}
static int list_count(uint32_t node) {
    int n = 0;
    for (; node; node = rds32(node + 4))
        if (rds32(node)) n++;
    return n;
}
static uint32_t list_nth(uint32_t node, int i) {
    for (; node; node = rds32(node + 4))
        if (rds32(node) && i-- == 0) return rds32(node);
    return 0;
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

static uint32_t biped(uint32_t f) {
    return f ? fme_component(f, "TESBipedModelForm") : 0;
}
static int c_armor_ar(const FMECall *c, double *r) {
    A(1) uint32_t f = base_of(c, a[0].u);
    if (f && FORM_TYPE(f) == FT_ARMO) *r = rds16(f + 0x178);
    echo_num("GetArmorAR", *r);
    return 1;
}
static int c_set_armor_ar(const FMECall *c, double *r) {
    A(2) uint32_t f = base_of(c, a[1].u);
    if (f && FORM_TYPE(f) == FT_ARMO) wrs16(f + 0x178, (uint16_t)(int)num(&a[0]));
    return 1;
}
static int c_armor_dt(const FMECall *c, double *r) {
    A(1) uint32_t f = base_of(c, a[0].u);
    if (f && FORM_TYPE(f) == FT_ARMO) *r = rdsf(f + 0x17c);
    echo_num("GetArmorDT", *r);
    return 1;
}
static int c_set_armor_dt(const FMECall *c, double *r) {
    A(2) uint32_t f = base_of(c, a[1].u);
    if (f && FORM_TYPE(f) == FT_ARMO) wrsf(f + 0x17c, (float)num(&a[0]));
    return 1;
}
static int c_is_pa(const FMECall *c, double *r) {
    A(1) uint32_t b = biped(base_of(c, a[0].u));
    *r = b && (rds8(b + 8) & 0x20);
    echo_num("IsPowerArmor", *r);
    return 1;
}
static int c_set_pa(const FMECall *c, double *r) {
    A(2) uint32_t b = biped(base_of(c, a[1].u));
    if (b) wrs8(b + 8, num(&a[0]) != 0 ? rds8(b + 8) | 0x20 : rds8(b + 8) & ~0x20);
    return 1;
}
static int c_slots(const FMECall *c, double *r) {
    A(1) uint32_t b = biped(base_of(c, a[0].u));
    *r = b ? rds32(b + 4) : 0;
    echo_num("GetEquipmentSlotsMask", *r);
    return 1;
}
static int c_set_slots(const FMECall *c, double *r) {
    A(2) uint32_t b = biped(base_of(c, a[1].u));
    if (b) wrs32(b + 4, (uint32_t)(int64_t)num(&a[0]));
    return 1;
}
static int c_biped_mask(const FMECall *c, double *r) {
    A(1) uint32_t b = biped(base_of(c, a[0].u));
    *r = b ? rds8(b + 8) : 0;
    return 1;
}
static int c_set_biped_mask(const FMECall *c, double *r) {
    A(2) uint32_t b = biped(base_of(c, a[1].u));
    if (b) wrs8(b + 8, (uint8_t)(int64_t)num(&a[0]));
    return 1;
}
// playable: armor (biped flag 0x40 = not playable), weapons (flags1 0x80 = not playable)
static int c_is_playable(const FMECall *c, double *r) {
    A(1) uint32_t f = base_of(c, a[0].u);
    if (!f) return 1;
    if (FORM_TYPE(f) == FT_WEAP)
        *r = !(rds8(f + 0x100) & 0x80);
    else {
        uint32_t b = biped(f);
        *r = b ? !(rds8(b + 8) & 0x40) : 1;
    }
    echo_num("IsPlayable", *r);
    return 1;
}
static int c_set_playable(const FMECall *c, double *r) {
    A(2) uint32_t f = base_of(c, a[1].u);
    int on = num(&a[0]) != 0;
    if (!f) return 1;
    if (FORM_TYPE(f) == FT_WEAP)
        wrs8(f + 0x100, on ? rds8(f + 0x100) & ~0x80 : rds8(f + 0x100) | 0x80);
    else {
        uint32_t b = biped(f);
        if (b) wrs8(b + 8, on ? rds8(b + 8) & ~0x40 : rds8(b + 8) | 0x40);
    }
    return 1;
}

static uint32_t abd(uint32_t f) {
    return f ? fme_component(f, "TESActorBaseData") : 0;
}
static int c_abflags_low(const FMECall *c, double *r) {
    A(1) uint32_t d = abd(base_of(c, a[0].u));
    *r = d ? (rds32(d + 4) & 0xffff) : 0;
    echo_num("GetActorBaseFlagsLow", *r);
    return 1;
}
static int c_abflags_high(const FMECall *c, double *r) {
    A(1) uint32_t d = abd(base_of(c, a[0].u));
    *r = d ? (rds32(d + 4) >> 16) : 0;
    return 1;
}
static int c_set_abflags_low(const FMECall *c, double *r) {
    A(2) uint32_t d = abd(base_of(c, a[1].u));
    if (d) wrs32(d + 4, (rds32(d + 4) & 0xffff0000u) | ((uint32_t)(int64_t)num(&a[0]) & 0xffff));
    return 1;
}
static int c_set_abflags_high(const FMECall *c, double *r) {
    A(2) uint32_t d = abd(base_of(c, a[1].u));
    if (d) wrs32(d + 4, (rds32(d + 4) & 0xffff) | ((uint32_t)(int64_t)num(&a[0]) << 16));
    return 1;
}
static int c_num_factions(const FMECall *c, double *r) {
    A(1) uint32_t d = abd(base_of(c, a[0].u));
    *r = d ? list_count(d + 0x2c) : 0;
    echo_num("GetBaseNumFactions", *r);
    return 1;
}
static int c_nth_faction(const FMECall *c, double *r) {
    A(2) uint32_t d = abd(base_of(c, a[1].u));
    uint32_t fr = d ? list_nth(d + 0x2c, (int)num(&a[0])) : 0;
    ret_form(r, fr ? rds32(fr) : 0);
    echo_form("GetBaseNthFaction", r);
    return 1;
}
static int c_nth_rank(const FMECall *c, double *r) {
    A(2) uint32_t d = abd(base_of(c, a[1].u));
    uint32_t fr = d ? list_nth(d + 0x2c, (int)num(&a[0])) : 0;
    *r = fr ? (int8_t)rds8(fr + 4) : 0;
    return 1;
}
static int c_num_ranks(const FMECall *c, double *r) {
    A(1) uint32_t f = a[0].u;
    *r = f && FORM_TYPE(f) == FT_FACT ? list_count(f + 0x3c) : 0;
    echo_num("GetNumRanks", *r);
    return 1;
}
static uint32_t aiform(uint32_t f) {
    return f ? fme_component(f, "TESAIForm") : 0;
}
const char *fme_form_name(uint32_t form);
// ---- AI packages and quest objectives (behaviour from xNVSE's source, Commands_Packages.cpp, Commands_Quest.cpp and
// its list helpers; written here) ----
// TESPackage (form type 0x49): location data through +0x2c {type (byte), radius +4, object +8}, target data through
// +0x30 {type (byte), target +4, count +8}. A DialoguePackage (vtable 0x1092f6c): speaker +0x94, subject +0xb0,
// target +0xb4. An actor's running package: its process (+0x68), virtual 0x27c. A base's package list: TESAIForm +0x18.
static int is_pkg(uint32_t f) {
    return f && FORM_TYPE(f) == 0x49;
}
static int is_actor_ref(uint32_t f) {
    return f && (FORM_TYPE(f) == 59 || FORM_TYPE(f) == 60);
}
static uint32_t current_package(uint32_t actor) {
    uint32_t pr = is_actor_ref(actor) ? rds32(actor + 0x68) : 0;
    return pr ? fx->call_this(rds32(rds32(pr) + 0x27c), pr, 0, NULL) : 0;
}
static int c_currentpackage(const FMECall *c, double *r) {
    A(1) uint32_t who = a[0].u ? a[0].u : c->this_obj, p = who ? current_package(who) : 0;
    ret_form(r, p);
    if (who && is_actor_ref(who) && rds32(who + 0x68) && fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("GetCurrentPackage >> [%08X] ", id);
    }
    return 1;
}
static int dialogue_who(const FMECall *c, double *r, uint32_t off, const char *name) {
    *r = 0;
    if (!c->this_obj) return 1;
    uint32_t p = current_package(c->this_obj), w = p && rds32(p) == 0x01092f6cu ? rds32(p + off) : 0;
    ret_form(r, w);
    if (fx->is_console()) {
        uint32_t id;
        memcpy(&id, r, 4);
        fx->console_print("%s >> %10X", name, id);
    }
    return 1;
}
static int c_dialoguetarget(const FMECall *c, double *r) {
    return dialogue_who(c, r, 0xb4, "GetDialogueTarget");
}
static int c_dialoguesubject(const FMECall *c, double *r) {
    return dialogue_who(c, r, 0xb0, "GetDialogueSubject");
}
static int c_dialoguespeaker(const FMECall *c, double *r) {
    return dialogue_who(c, r, 0x94, "GetDialogueSpeaker");
}
// a package's location / target record, made with NVSE's defaults when asked for and absent
static uint32_t pkg_location(uint32_t p, int make) {
    uint32_t l = rds32(p + 0x2c);
    if (l || !make) return l;
    l = fx->alloc(12);
    if (!l) return 0;
    wrs8(l, 2);
    wrs32(l + 4, 0);
    wrs32(l + 8, 0);
    wrs32(p + 0x2c, l);
    return l;   // "current location"
}
static uint32_t pkg_target(uint32_t p, int make) {
    uint32_t t = rds32(p + 0x30);
    if (t || !make) return t;
    t = fx->alloc(16);
    if (!t) return 0;
    wrs8(t, 2);
    wrs32(t + 4, 1);
    wrs32(t + 8, 0);
    wrs32(p + 0x30, t);
    return t;   // object type "activators", count 0
}
// SetPackageLocationReference package [ref]: the package's location becomes "near" the reference (or the caller)
static int c_setpkglocref(const FMECall *c, double *r) {
    A(2) uint32_t ref = a[1].u ? a[1].u : c->this_obj;
    if (!ref || !is_pkg(a[0].u)) return 1;
    uint32_t l = pkg_location(a[0].u, 1);
    if (l) {
        wrs8(l, 0);
        wrs32(l + 8, ref);
    }
    return 1;
}
// GetPackageLocation package: the reference, cell or object the location names (its form), or the object type code
static int c_pkglocation(const FMECall *c, double *r) {
    A(1) uint32_t p = a[0].u;
    if (!is_pkg(p) || !rds32(p + 0x2c)) return 1;
    uint32_t l = rds32(p + 0x2c), o = rds32(l + 8), t = rds8(l);
    if (!o) return 1;
    if (t == 0 || t == 1 || t == 4)
        ret_form(r, o);
    else if (t == 5) {
        *r = 0;
        memcpy(r, &o, 4);
    }
    return 1;
}
static int c_setpkglocradius(const FMECall *c, double *r) {
    A(2) uint32_t p = a[0].u;
    if (is_pkg(p) && rds32(p + 0x2c)) wrs32(rds32(p + 0x2c) + 4, (uint32_t)(float)num(&a[1]));
    return 1;
}
static int c_pkglocradius(const FMECall *c, double *r) {
    A(1) uint32_t p = a[0].u;
    if (is_pkg(p) && rds32(p + 0x2c)) *r = rds32(rds32(p + 0x2c) + 4);
    return 1;
}
// SetPackageTargetReference package [ref]: the target becomes that reference, at the default distance of 150
static int c_setpkgtargetref(const FMECall *c, double *r) {
    A(2) uint32_t ref = a[1].u ? a[1].u : c->this_obj;
    if (!ref || !is_pkg(a[0].u)) return 1;
    uint32_t t = pkg_target(a[0].u, 1);
    if (t) {
        wrs8(t, 0);
        wrs32(t + 4, ref);
        wrs32(t + 8, 150);
    }
    return 1;
}
static int c_setpkgtargetcount(const FMECall *c, double *r) {
    A(2) uint32_t p = a[0].u;
    if (is_pkg(p) && rds32(p + 0x30)) wrs32(rds32(p + 0x30) + 8, a[1].u);
    return 1;
}
static int c_pkgtargetcount(const FMECall *c, double *r) {
    A(1) uint32_t p = a[0].u;
    if (is_pkg(p) && rds32(p + 0x30)) *r = rds32(rds32(p + 0x30) + 8);
    return 1;
}
// the package list of an actor's base form, edited: index -1 is the end
static uint32_t ai_of(const FMECall *c, uint32_t ref) {
    if (!ref) ref = c->this_obj;
    return ref && is_actor_ref(ref) ? aiform(rds32(ref + 0x20)) : 0;
}
static uint32_t node_at(uint32_t head, int i) {
    if (i < 0) return 0;
    for (uint32_t n = head; n; n = rds32(n + 4))
        if (i-- == 0) return n;
    return 0;
}
static uint32_t node_last(uint32_t head, int *idx) {
    int i = 0;
    uint32_t n = head;
    while (rds32(n + 4)) {
        n = rds32(n + 4);
        i++;
    }
    if (idx) *idx = i;
    return n;
}
static int node_insert(uint32_t node,
                       uint32_t item) {   // the item takes this place; what was here moves to a new next node
    uint32_t nn = fx->alloc(8);
    if (!nn) return 0;
    wrs32(nn, rds32(node));
    wrs32(nn + 4, rds32(node + 4));
    wrs32(node, item);
    wrs32(node + 4, nn);
    return 1;
}
static int c_setnthpackage(const FMECall *c, double *r) {
    A(3) uint32_t ai = ai_of(c, a[2].u), p = a[0].u;
    int i = (int32_t)a[1].u;
    if (!ai || !is_pkg(p)) return 1;
    uint32_t n = i == -1 ? node_last(ai + 0x18, NULL) : node_at(ai + 0x18, i);
    if (!n) return 1;
    uint32_t old = rds32(n);
    wrs32(n, p);
    ret_form(r, old);
    return 1;
}
static int c_addpackageat(const FMECall *c, double *r) {
    FMEArg a[3] = {{0}};
    *r = 0;
    {
        extern int fme_args_any_form;
        fme_args_any_form = 1;
    }
    fx->extract_args(c, a, 3);
    uint32_t ai = ai_of(c, a[2].u), p = a[0].u, head = ai + 0x18;
    int i = (int32_t)a[1].u;
    if (!ai || !is_pkg(p)) return 1;
    if (i == 0) {
        if (rds32(head))
            node_insert(head, p);
        else
            wrs32(head, p);
        *r = 0;
    } else if (i == -1) {
        int at;
        uint32_t n = node_last(head, &at);
        if (rds32(n)) {
            uint32_t nn = fx->alloc(8);
            if (nn) {
                wrs32(nn, p);
                wrs32(nn + 4, 0);
                wrs32(n + 4, nn);
            }
        } else
            wrs32(n, p);
        *r = at;   // NVSE reports the index of the node that was last
    } else {
        uint32_t n = node_at(head, i);
        if (!n) {
            *r = -1;
            return 1;
        }
        node_insert(n, p);
        *r = i;
    }
    return 1;
}
static uint32_t list_remove_nth(uint32_t head, int i) {
    if (i <= 0) {
        uint32_t old = rds32(head), nx = rds32(head + 4);
        if (nx) {
            wrs32(head, rds32(nx));
            wrs32(head + 4, rds32(nx + 4));
        } else
            wrs32(head, 0);
        return old;
    }
    uint32_t n = head;
    while (rds32(n + 4) && --i)
        n = rds32(n + 4);
    if (i) return 0;
    uint32_t nx = rds32(n + 4), old = rds32(nx);
    wrs32(n + 4, rds32(nx + 4));
    return old;
}
static int c_removepackageat(const FMECall *c, double *r) {
    A(2) uint32_t ai = ai_of(c, a[1].u);
    if (!ai) return 1;
    int i = (int32_t)a[0].u;
    ret_form(r, list_remove_nth(ai + 0x18, i == -1 ? -2 : i));
    return 1;
}
static int c_removeallpackages(const FMECall *c, double *r) {
    A(1) uint32_t ai = ai_of(c, a[0].u);
    if (!ai) return 1;
    *r = list_count(ai + 0x18);
    wrs32(ai + 0x18, 0);
    wrs32(ai + 0x1c, 0);
    return 1;
}
// quests: a quest's list of variables-or-objectives is at +0x4c (an objective's number at +4); the player's current
// quest at +0x6b8 and current objectives at +0x6bc
static int c_questobjectivecount(const FMECall *c, double *r) {
    A(1) uint32_t q = a[0].u;
    if (!q) return 1;
    *r = list_count(q + 0x4c);
    if (fx->is_console()) fx->console_print("%s has %d objectives", fme_form_name(q), (int)*r);
    return 1;
}
static int c_nthquestobjective(const FMECall *c, double *r) {
    A(2) uint32_t q = a[0].u, o = q ? list_nth(q + 0x4c, (int32_t)a[1].u) : 0;
    if (o) *r = rds32(o + 4);
    return 1;
}
static int c_currentobjective(const FMECall *c, double *r) {
    (void)c;
    uint32_t pl = fx->lookup_form(0x14), o = pl ? list_nth(pl + 0x6bc, 0) : 0;
    if (o) *r = rds32(o + 4);
    return 1;
}
static int c_setcurrentquest(const FMECall *c, double *r) {
    A(1) uint32_t pl = fx->lookup_form(0x14);
    if (pl) wrs32(pl + 0x6b8, a[0].u);
    return 1;
}
// ---- small actor and reference facts (behaviour from xNVSE's source, Commands_Misc.cpp; written here) ----
// GetRespawn / SetRespawn: the base form's "respawn" flag (TESActorBaseData flags +4, bit 3) of the given actor or the
// caller. GetPermanent: the base form's quest-item flag (0x400); SetPermanent sets that flag on the reference itself
// and marks it changed (TESForm::MarkAsModified, virtual 0x48). GetAgeClass: -1 when the actor has no race; 0 for a
// child race (flag 4, or "CHILD" in the race's name), 3 "OLDAGED", 2 "OLD", else 1. GetPerkRank / GetAltPerkRank
// perk [actor]: Actor::GetPerkRank (virtual 0x4a0), -1 for no perk or actor.
static uint32_t actor_or_self(const FMECall *c, uint32_t f) {
    if (!is_actor_ref(f)) f = c->this_obj;
    return is_actor_ref(f) ? f : 0;
}
static int c_getrespawn(const FMECall *c, double *r) {
    A(1) uint32_t who = actor_or_self(c, a[0].u), d = who ? fme_component(rds32(who + 0x20), "TESActorBaseData") : 0;
    if (d) *r = (rds32(d + 4) & 8) ? 1 : 0;
    if (fx->is_console()) fx->console_print("GetRespawn: %.0f", *r);
    return 1;
}
static int c_setrespawn(const FMECall *c, double *r) {
    A(2) uint32_t who = actor_or_self(c, a[1].u), d = who ? fme_component(rds32(who + 0x20), "TESActorBaseData") : 0;
    if (d) wrs32(d + 4, a[0].u ? rds32(d + 4) | 8 : rds32(d + 4) & ~8u);
    return 1;
}
static int c_getpermanent(const FMECall *c, double *r) {
    A(1)
    uint32_t o = a[0].u && FORM_TYPE(a[0].u) >= 58 && FORM_TYPE(a[0].u) <= 64 ? a[0].u : c->this_obj,
             b = o ? rds32(o + 0x20) : 0;
    if (b) *r = (rds32(b + 8) & 0x400) ? 1 : 0;
    if (fx->is_console()) fx->console_print("GetPermanent: %.0f", *r);
    return 1;
}
static int c_setpermanent(const FMECall *c, double *r) {
    A(2) uint32_t o = a[1].u ? a[1].u : c->this_obj;
    if (!o) return 1;
    wrs32(o + 8, a[0].u ? rds32(o + 8) | 0x400 : rds32(o + 8) & ~0x400u);
    uint32_t one = 1;
    fx->call_this(rds32(rds32(o) + 0x48), o, 1, &one);
    return 1;
}
static int c_getageclass(const FMECall *c, double *r) {
    A(1)
    uint32_t who = actor_or_self(c, a[0].u),
             base = who ? rds32(who + 0x20) : 0, race = base && FORM_TYPE(base) == 0x2a ? rds32(base + 0x110) : 0;
    if (!race)
        *r = -1;
    else if (rds32(race + 0x70) & 4)
        *r = 0;
    else {
        const char *nm = gp(rds32(race + 0x1c));
        *r = 1;
        if (nm) {
            char up[256];
            size_t i;
            for (i = 0; nm[i] && i < 255; i++)
                up[i] = (char)toupper((unsigned char)nm[i]);
            up[i] = 0;
            *r = strstr(up, "CHILD") ? 0 : strstr(up, "OLDAGED") ? 3 : strstr(up, "OLD") ? 2 : 1;
        }
    }
    if (fx->is_console()) fx->console_print("GetAgeClass: %.0f", *r);
    return 1;
}
static int perk_rank(const FMECall *c, double *r, int alt) {
    A(2) *r = -1;
    uint32_t perk = a[0].u;
    if (!perk || FORM_TYPE(perk) != 0x56) return 1;
    uint32_t who = actor_or_self(c, a[1].u);
    if (who) {
        uint32_t pa[2] = {perk, (uint32_t)alt};
        *r = fx->call_this(rds32(rds32(who) + 0x4a0), who, 2, pa) & 0xff;
    }
    if (fx->is_console()) fx->console_print(alt ? "GetAltPerkRank: %.0f" : "GetPerkRank: %.0f", *r);
    return 1;
}
static int c_getperkrank(const FMECall *c, double *r) {
    return perk_rank(c, r, 0);
}
static int c_getaltperkrank(const FMECall *c, double *r) {
    return perk_rank(c, r, 1);
}
static int c_pkg_count(const FMECall *c, double *r) {
    A(1) uint32_t ai = aiform(base_of(c, a[0].u));
    *r = ai ? list_count(ai + 0x18) : 0;
    echo_num("GetPackageCount", *r);
    return 1;
}
static int c_nth_pkg(const FMECall *c, double *r) {
    A(2) uint32_t ai = aiform(base_of(c, a[1].u));
    ret_form(r, ai ? list_nth(ai + 0x18, (int)num(&a[0])) : 0);
    echo_form("GetNthPackage", r);
    return 1;
}

static uint32_t npc(const FMECall *c, uint32_t arg) {
    uint32_t f = base_of(c, arg);
    return f && FORM_TYPE(f) == FT_NPC ? f : 0;
}
#define NPC_GET_FORM(fn, off, nm)                                                                                      \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(1) uint32_t n = npc(c, a[0].u);                                                                              \
        ret_form(r, n ? rds32(n + off) : 0);                                                                           \
        echo_form(nm, r);                                                                                              \
        return 1;                                                                                                      \
    }
#define NPC_SET_FORM(fn, off, ft)                                                                                      \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(2) uint32_t n = npc(c, a[1].u);                                                                              \
        if (n && a[0].u && FORM_TYPE(a[0].u) == ft) wrs32(n + off, a[0].u);                                            \
        return 1;                                                                                                      \
    }
#define NPC_GET_F(fn, off, nm)                                                                                         \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(1) uint32_t n = npc(c, a[0].u);                                                                              \
        *r = n ? rdsf(n + off) : 0;                                                                                    \
        echo_num(nm, *r);                                                                                              \
        return 1;                                                                                                      \
    }
#define NPC_SET_F(fn, off)                                                                                             \
    static int fn(const FMECall *c, double *r) {                                                                       \
        A(2) uint32_t n = npc(c, a[1].u);                                                                              \
        if (n) wrsf(n + off, (float)num(&a[0]));                                                                       \
        return 1;                                                                                                      \
    }
NPC_GET_FORM(c_hair, 0x1b8, "GetHair")
NPC_SET_FORM(c_set_hair, 0x1b8, FT_HAIR) NPC_GET_FORM(c_eyes, 0x1c0, "GetEyes") NPC_SET_FORM(c_set_eyes, 0x1c0, FT_EYES)
    NPC_GET_FORM(c_class, 0x130, "GetClass") NPC_GET_F(c_hairlen, 0x1bc, "GetHairLength")
        NPC_SET_F(c_set_hairlen, 0x1bc) NPC_GET_F(c_height, 0x1f4, "GetNPCHeight") NPC_SET_F(c_set_height, 0x1f4)
            NPC_GET_F(c_weight, 0x1f8, "GetNPCWeight") NPC_SET_F(c_set_weight, 0x1f8)
    // hair colour: packed 0x00BBGGRR; which 0 red, 1 green, 2 blue
    static int c_haircolor(const FMECall *c, double *r) {
    A(2) uint32_t n = npc(c, a[1].u);
    int w = (int)num(&a[0]);   // 1 red, 2 green, 3 blue; 0 the three together (red lowest): as xNVSE answers on Windows
    if (n && w >= 1 && w <= 3)
        *r = (rds32(n + 0x1d8) >> (8 * (w - 1))) & 0xff;
    else if (n && w == 0)
        *r = rds32(n + 0x1d8) & 0xffffff;
    return 1;
}
static int c_set_haircolor(const FMECall *c, double *r) {
    A(2) uint32_t n = npc(c, a[1].u);
    uint32_t v = (uint32_t)(int64_t)num(&a[0]);
    if (n) wrs32(n + 0x1d8, v & 0xffffff);
    return 1;
}
static int c_race(const FMECall *c, double *r) {
    A(1) uint32_t f = base_of(c, a[0].u);
    uint32_t rf = f ? fme_component(f, "TESRaceForm") : 0;
    ret_form(r, rf ? rds32(rf + 4) : 0);
    echo_form("GetRace", r);
    return 1;
}
static int c_hairflags(const FMECall *c, double *r) {
    A(2) uint32_t f = a[0].u ? a[0].u : a[1].u;
    *r = f && FORM_TYPE(f) == FT_HAIR ? rds8(f + 0x48) : 0;
    return 1;
}
static int c_eyesflags(const FMECall *c, double *r) {
    A(2) uint32_t f = a[0].u ? a[0].u : a[1].u;
    *r = f && FORM_TYPE(f) == FT_EYES ? rds8(f + 0x30) : 0;
    return 1;
}

static const struct {
    const char *n;
    FMEExecute f;
} batch3[] = {
    {"GetArmorAR", c_armor_ar},
    {"SetArmorAR", c_set_armor_ar},
    {"GetArmorDT", c_armor_dt},
    {"SetArmorDT", c_set_armor_dt},
    {"IsPowerArmor", c_is_pa},
    {"SetIsPowerArmor", c_set_pa},
    {"GetEquipmentSlotsMask", c_slots},
    {"SetEquipmentSlotsMask", c_set_slots},
    {"GetEquipmentBipedMask", c_biped_mask},
    {"SetEquipmentBipedMask", c_set_biped_mask},
    {"IsPlayable", c_is_playable},
    {"SetIsPlayable", c_set_playable},
    {"GetActorBaseFlagsLow", c_abflags_low},
    {"GetActorBaseFlagsHigh", c_abflags_high},
    {"SetActorBaseFlagsLow", c_set_abflags_low},
    {"SetActorBaseFlagsHigh", c_set_abflags_high},
    {"GetBaseNumFactions", c_num_factions},
    {"GetBaseNthFaction", c_nth_faction},
    {"GetBaseNthRank", c_nth_rank},
    {"GetNumRanks", c_num_ranks},
    {"GetPackageCount", c_pkg_count},
    {"GetRespawn", c_getrespawn},
    {"SetRespawn", c_setrespawn},
    {"GetPermanent", c_getpermanent},
    {"SetPermanent", c_setpermanent},
    {"GetAgeClass", c_getageclass},
    {"GetPerkRank", c_getperkrank},
    {"GetAltPerkRank", c_getaltperkrank},
    {"GetCurrentPackage", c_currentpackage},
    {"GetDialogueTarget", c_dialoguetarget},
    {"GetDialogueSubject", c_dialoguesubject},
    {"GetDialogueSpeaker", c_dialoguespeaker},
    {"SetPackageLocationReference", c_setpkglocref},
    {"GetPackageLocation", c_pkglocation},
    {"SetPackageLocationRadius", c_setpkglocradius},
    {"GetPackageLocationRadius", c_pkglocradius},
    {"SetPackageTargetReference", c_setpkgtargetref},
    {"SetPackageTargetCount", c_setpkgtargetcount},
    {"GetPackageTargetCount", c_pkgtargetcount},
    {"SetNthPackage", c_setnthpackage},
    {"AddPackageAt", c_addpackageat},
    {"RemovePackageAt", c_removepackageat},
    {"RemoveAllPackages", c_removeallpackages},
    {"GetQuestObjectiveCount", c_questobjectivecount},
    {"GetNthQuestObjective", c_nthquestobjective},
    {"GetCurrentObjective", c_currentobjective},
    {"SetCurrentQuest", c_setcurrentquest},
    {"GetNthPackage", c_nth_pkg},
    {"GetHair", c_hair},
    {"SetHair", c_set_hair},
    {"GetEyes", c_eyes},
    {"SetEyes", c_set_eyes},
    {"GetClass", c_class},
    {"GetHairLength", c_hairlen},
    {"SetHairLength", c_set_hairlen},
    {"GetNPCHeight", c_height},
    {"SetNPCHeight", c_set_height},
    {"GetNPCWeight", c_weight},
    {"SetNPCWeight", c_set_weight},
    {"GetHairColor", c_haircolor},
    {"SetHairColor", c_set_haircolor},
    {"GetRace", c_race},
    {"GetHairFlags", c_hairflags},
    {"GetEyesFlags", c_eyesflags},
};

// ---- GenericAddForm / GenericReplaceForm / GenericDeleteForm / GenericGetForm / GenericCheckForm
// which: 0 a race's hairs, 1 a race's eyes, 5 an actor base's packages, 6 its spells, 7 its leveled spells, 10 an
// NPC's head parts, 13 a form list. Index -2 is "the end". Behaviour as read in xNVSE's Commands_Misc.cpp and its
// list template, oddities kept: adding at the end returns the index of the element that was last before it,
// deleting at "the end" (or any index below 1) removes the first element, and a failed call leaves -1.
static uint32_t generic_list(const FMECall *c, int which, uint32_t owner, uint32_t form, int no_form) {
    uint32_t actor = owner ? owner : (c->this_obj ? rds32(c->this_obj + 0x20) : 0);
    if (actor && is_ref(actor)) actor = rds32(actor + 0x20);
    int is_base = actor && (FORM_TYPE(actor) == 0x2a || FORM_TYPE(actor) == 0x2b);
    uint8_t ft = form ? FORM_TYPE(form) : 0;
    switch (which) {
    case 0: return owner && FORM_TYPE(owner) == 0x0c && (no_form || ft == 0x0a) ? owner + 0x8c : 0;
    case 1: return owner && FORM_TYPE(owner) == 0x0c && (no_form || ft == 0x0b) ? owner + 0xa8 : 0;
    case 5: {
        uint32_t ai = is_base ? fme_component(actor, "TESAIForm") : 0;
        return ai && (no_form || ft == 0x49) ? ai + 0x18 : 0;
    }
    case 6:
    case 7: {
        uint32_t sl = is_base ? fme_component(actor, "TESSpellList") : 0;
        return sl && (no_form || ft == 0x14) ? sl + (which == 6 ? 4 : 0xc) : 0;
    }
    case 10: return actor && FORM_TYPE(actor) == 0x2a && (no_form || ft == 0x09) ? actor + 0x1dc : 0;
    case 13: return owner && FORM_TYPE(owner) == 0x55 && (no_form || form) ? owner + 0x18 : 0;
    }
    return 0;
}
static uint32_t gl_nth_node(uint32_t head, int i) {
    if (i < 0) return 0;
    for (uint32_t n = head; n; n = rds32(n + 4))
        if (i-- == 0) return n;
    return 0;
}
static uint32_t gl_last_node(uint32_t head, int *idx) {
    int i = 0;
    uint32_t n = head;
    while (rds32(n + 4)) {
        n = rds32(n + 4);
        i++;
    }
    if (idx) *idx = i;
    return n;
}
static void gl_insert(uint32_t node, uint32_t item) {   // before the node's own element
    uint32_t nn = fx->alloc(8);
    if (!nn) return;
    wrs32(nn, rds32(node));
    wrs32(nn + 4, rds32(node + 4));
    wrs32(node, item);
    wrs32(node + 4, nn);
}
static void gl_free(uint32_t addr) {
    if (!addr) return;
    if (addr < 0x40000000u && fx && fx->call) {
        fx->call(0x00401030u, 1, &addr);
        return;
    }
    fx->free(addr);
}
static void gl_remove_next(uint32_t node) {
    uint32_t nx = rds32(node + 4);
    if (!nx) return;
    wrs32(node + 4, rds32(nx + 4));
    gl_free(nx);
}
static int generic_form(const FMECall *c, double *r, int action) {   // 0 add, 1 replace, 2 delete, 3 get, 4 check
    *r = -1;
    int no_form = action == 2 || action == 3;
    FMEArg a[4] = {{0}};
    fme_args_any_form = 1;
    if (!fx->extract_args(c, a, action == 0 || action == 1 ? 4 : 3)) return 1;
    int which = (int)a[0].u;
    uint32_t owner = a[1].u, form = no_form ? 0 : a[2].u;
    const FMEArg *ia = no_form ? &a[2] : &a[3];
    int n = action == 4 || ia->type == FME_PARAM_ABSENT ? -2 : (int)(int32_t)ia->u;
    uint32_t head = generic_list(c, which, owner, form, no_form);
    if (!head || (!form && !no_form)) return 1;
    uint32_t node, got = 0;
    switch (action) {
    case 0: {
        int index = n;
        if (n == 0) {
            if (rds32(head))
                gl_insert(head, form);
            else
                wrs32(head, form);
        } else if (n == -2) {
            node = gl_last_node(head, &index);
            if (rds32(node)) {
                uint32_t nn = fx->alloc(8);
                if (nn) {
                    wrs32(nn, form);
                    wrs32(nn + 4, 0);
                    wrs32(node + 4, nn);
                }
            } else
                wrs32(node, form);
        } else {
            node = gl_nth_node(head, n);
            if (!node)
                index = -1;
            else
                gl_insert(node, form);
        }
        if (index != -1) *r = index;
        if (fx->is_console()) fx->console_print("GenericAddForm: Which: %d, Index: %d", which, index);
        return 1;
    }
    case 1:
        node = n == -2 ? gl_last_node(head, NULL) : gl_nth_node(head, n);
        if (node) {
            got = rds32(node);
            wrs32(node, form);
        }
        break;
    case 2:
        if (n <= 0) {
            got = rds32(head);
            uint32_t nx = rds32(head + 4);
            if (nx) {
                wrs32(head, rds32(nx));
                wrs32(head + 4, rds32(nx + 4));
                gl_free(nx);
            } else
                wrs32(head, 0);
        } else {
            node = head;
            int k = n;
            while (rds32(node + 4) && --k)
                node = rds32(node + 4);
            if (!k && rds32(node + 4)) {
                got = rds32(rds32(node + 4));
                gl_remove_next(node);
            }
        }
        break;
    case 3:
        node = n == -2 ? gl_last_node(head, NULL) : gl_nth_node(head, n);
        got = node ? rds32(node) : 0;
        break;
    case 4: {
        int i = 0;
        for (node = head; node; node = rds32(node + 4)) {
            uint32_t f = rds32(node);
            if (!f) continue;
            if (FORM_ID(f) == FORM_ID(form)) {
                *r = i;
                return 1;
            }
            i++;
        }
        *r = -2;
        return 1;
    }
    }
    if (got) ret_form(r, got);
    return 1;
}
static int c_generic_add(const FMECall *c, double *r) {
    return generic_form(c, r, 0);
}
static int c_generic_replace(const FMECall *c, double *r) {
    return generic_form(c, r, 1);
}
static int c_generic_delete(const FMECall *c, double *r) {
    return generic_form(c, r, 2);
}
static int c_generic_get(const FMECall *c, double *r) {
    return generic_form(c, r, 3);
}
static int c_generic_check(const FMECall *c, double *r) {
    return generic_form(c, r, 4);
}

// the lookup fme_nvse.c uses for commands it doesn't implement itself
FMEExecute nvse_forms_lookup(const char *name, uint16_t op) {
    fx = fme_api();
    for (size_t i = 0; i < sizeof batch3 / sizeof batch3[0]; i++)
        if (!strcmp(name, batch3[i].n)) return batch3[i].f;
    if (!strcmp(name, "GenericAddForm")) return c_generic_add;
    if (!strcmp(name, "GenericReplaceForm")) return c_generic_replace;
    if (!strcmp(name, "GenericDeleteForm")) return c_generic_delete;
    if (!strcmp(name, "GenericGetForm")) return c_generic_get;
    if (!strcmp(name, "GenericCheckForm")) return c_generic_check;
    if (!strcmp(name, "GetWeaponItemMod")) return c_itemmod;
    if (!strcmp(name, "GetWeaponItemModEffect")) return c_itemmod_effect;
    if (!strcmp(name, "GetWeaponItemModValue1")) return c_itemmod_v1;
    if (!strcmp(name, "GetWeaponItemModValue2")) return c_itemmod_v2;
    int set = !strncmp(name, "Set", 3);
    if (!set && strncmp(name, "Get", 3)) return NULL;
    for (int i = 0; i < NFIELDS; i++)
        if (!strcmp(name + 3, fields[i].name)) {
            if (set && (fields[i].kind == K_FLAG8 && fields[i].mask == 0x04)) return NULL;   // HasScope: read only
            by_op[op & 0x7fff] = &fields[i];
            if (set) is_set_op[op >> 3] |= (uint8_t)(1 << (op & 7));
            return c_field;
        }
    return NULL;
}
