// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// NVSE-compatible commands: form list editing and keyboard/mouse control.
// BGSListForm: a BSSimpleList of forms {item, next} embedded at +0x18, the count at +0x20. New nodes come from the
// game heap (the same allocator the game frees them with). Keys are DIK scan codes; 256-263 are mouse buttons.
#include <stdio.h>
#include <string.h>
#include "rt32.h"
#include "fme.h"

const FMEInterface *fme_api(void);
int nvse_param_count(uint16_t op);
int rt_dinput_key_down(int dik);
int fme_key_down(int dik);   // fme_jip.c: the keyboard, plus keys FME_AUTORUN holds
void fnv_input_control(int key, int what, int on);
int fnv_input_disabled(int key);
extern uint8_t rt_keys[256];
static const FMEInterface *fx;

#define FORM_TYPE(f) rds8((f) + 4)
#define FORM_ID(f) rds32((f) + 0xc)
enum { FT_FLST = 85 };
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
#define A(n)                                                                                                           \
    FMEArg a[n] = {{0}};                                                                                               \
    *r = 0;                                                                                                            \
    {                                                                                                                  \
        int k_ = nvse_param_count(c->opcode);                                                                          \
        if (k_ > n) k_ = n;                                                                                            \
        if (k_ && !fx->extract_args(c, a, k_)) return 1;                                                               \
    }

// ---- form lists ----
static uint32_t flst(uint32_t f) {
    return f && FORM_TYPE(f) == FT_FLST ? f : 0;
}
static int lcount(uint32_t l) {
    int n = 0;
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m)) n++;
    return n;
}
static void lsync(uint32_t l) {
    wrs32(l + 0x20, (uint32_t)lcount(l));
}
static uint32_t lnode(uint32_t l, int i) {
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m) && i-- == 0) return m;
    return 0;
}
static int lindex(uint32_t l, uint32_t f) {
    int i = 0;
    for (uint32_t m = l + 0x18; m; m = rds32(m + 4))
        if (rds32(m)) {
            if (rds32(m) == f) return i;
            i++;
        }
    return -1;
}
static int ladd(uint32_t l, uint32_t form, int at) {   // at < 0 or past the end: append; returns the index
    int n = lcount(l);
    if (at < 0 || at > n) at = n;
    if (n == 0) {
        wrs32(l + 0x18, form);
        lsync(l);
        return 0;
    }                // the embedded head holds the first item
    if (at == 0) {   // push the head's item into a new node after it
        uint32_t nn = gmalloc(8);
        wrs32(nn, rds32(l + 0x18));
        wrs32(nn + 4, rds32(l + 0x1c));
        wrs32(l + 0x18, form);
        wrs32(l + 0x1c, nn);
        lsync(l);
        return 0;
    }
    uint32_t prev = lnode(l, at - 1), nn = gmalloc(8);
    wrs32(nn, form);
    wrs32(nn + 4, rds32(prev + 4));
    wrs32(prev + 4, nn);
    lsync(l);
    return at;
}
static void lfree_node(uint32_t addr) {
    if (!addr) return;
    if (addr < 0x40000000u && fx && fx->call) {
        fx->call(0x00401030u, 1, &addr);
        return;
    }
    gfree(addr);
}
static uint32_t lremove_at(uint32_t l, int i) {
    uint32_t m = lnode(l, i);
    if (!m) return 0;
    uint32_t item = rds32(m), next = rds32(m + 4);
    if (m == l + 0x18) {   // the head: pull the next node into it
        if (next) {
            wrs32(m, rds32(next));
            wrs32(m + 4, rds32(next + 4));
            lfree_node(next);
        } else
            wrs32(m, 0);
    } else {
        uint32_t p = l + 0x18;
        while (rds32(p + 4) != m)
            p = rds32(p + 4);
        wrs32(p + 4, next);
        lfree_node(m);
    }
    lsync(l);
    return item;
}
// ListAddForm formList form [index] [checkForDup] (0x1442, nvse_cmds.inc): the index defaults to -1 (append) and
// checkForDup to 1. NVSE does not add a form a list already holds - it answers -1 and leaves the list alone - so a
// mod that adds twice by accident keeps the count MCM/JAM's lists expect. The optional checkForDup=0 asks for the
// duplicate anyway; script_ext.c's cmd_list_add_form checks unconditionally, which the default now matches.
static int c_list_add(const FMECall *c, double *r) {
    A(4) uint32_t l = flst(a[0].u);
    *r = -1;
    if (!l || !a[1].u) return 1;
    int check_dup = !(a[3].type != FME_PARAM_ABSENT && (int)num(&a[3]) == 0);
    if (check_dup && lindex(l, a[1].u) >= 0) return 1;
    *r = ladd(l, a[1].u, a[2].type != FME_PARAM_ABSENT ? (int)num(&a[2]) : -1);
    return 1;
}
int fme_list_add_form(uint32_t list, uint32_t form, int index, int check_dup) {
    uint32_t l = flst(list);
    if (!l || !form) return -1;
    if (check_dup && lindex(l, form) >= 0) return -1;
    return ladd(l, form, index);
}
// ListAddReference formList [index] [checkForDup] (0x1443, nvse_cmds.inc): the same, on the calling reference.
static int c_list_addref(const FMECall *c, double *r) {
    A(3) uint32_t l = flst(a[0].u);
    *r = -1;
    if (!l || !c->this_obj) return 1;
    int check_dup = !(a[2].type != FME_PARAM_ABSENT && (int)num(&a[2]) == 0);
    if (check_dup && lindex(l, c->this_obj) >= 0) return 1;
    *r = ladd(l, c->this_obj, a[1].type != FME_PARAM_ABSENT ? (int)num(&a[1]) : -1);
    return 1;
}
static int c_list_remove_nth(const FMECall *c, double *r) {
    A(2) uint32_t l = flst(a[0].u);
    if (!l) return 1;
    int i = a[1].type != FME_PARAM_ABSENT ? (int)num(&a[1]) : lcount(l) - 1;
    ret_form(r, lremove_at(l, i));
    return 1;
}
static int c_list_remove(const FMECall *c, double *r) {
    A(2) uint32_t l = flst(a[0].u);
    *r = -1;
    if (!l) return 1;
    int i = lindex(l, a[1].u);
    if (i >= 0) {
        lremove_at(l, i);
        *r = i;
    }
    return 1;
}
static int c_list_replace_nth(const FMECall *c, double *r) {
    A(3) uint32_t l = flst(a[0].u);
    if (!l || !a[1].u) return 1;
    int i = a[2].type != FME_PARAM_ABSENT ? (int)num(&a[2]) : lcount(l) - 1;
    uint32_t m = lnode(l, i);
    if (m) {
        ret_form(r, rds32(m));
        wrs32(m, a[1].u);
    }
    return 1;
}
static int c_list_replace(const FMECall *c, double *r) {
    A(3) uint32_t l = flst(a[0].u);
    *r = -1;
    if (!l || !a[1].u) return 1;
    int i = lindex(l, a[2].u);
    if (i >= 0) {
        wrs32(lnode(l, i), a[1].u);
        *r = i;
    }
    return 1;
}
static void list_clear(uint32_t l) {
    if (!l) return;
    while (lcount(l))
        lremove_at(l, lcount(l) - 1);
}
static int c_list_clear(const FMECall *c, double *r) {
    A(1) list_clear(flst(a[0].u));
    return 1;
}
// the same code for an extender plugin's own ListClear (fme_jip.c's PN_ListClear), which is ListClear at another
// opcode: the nodes of a BGSListForm are the game's, so both commands empty a list the same way. Read here, since the
// A() macro above asks fme_nvse.c for an NVSE command's parameters and a plugin's opcode has none listed.
int fme_nvse_list_clear(const FMECall *c, double *r) {
    if (!fx) fx = fme_api();
    FMEArg a[1] = {{0}};
    *r = 0;
    if (!fx->extract_args(c, a, 1)) return 1;
    list_clear(flst(a[0].u));
    return 1;
}
static int c_isrefinlist(const FMECall *c, double *r) {
    A(2) uint32_t l = flst(a[0].u);
    *r = l ? lindex(l, a[1].u) >= 0 : 0;
    echo_num("IsRefInList", *r);
    return 1;
}

// ---- keyboard and mouse ----
int fme_key_state(int k, int flags);   // fme_nvse.c
static int key_down(int k) {
    return fme_key_state(k, 1);
}
static int c_tap(const FMECall *c, double *r) {
    A(1) fnv_input_control((int)num(&a[0]), 1, 1);
    return 1;
}
static int c_hold(const FMECall *c, double *r) {
    A(1) fnv_input_control((int)num(&a[0]), 0, 1);
    return 1;
}
static int c_release(const FMECall *c, double *r) {
    A(1) fnv_input_control((int)num(&a[0]), 0, 0);
    return 1;
}
static int c_disable(const FMECall *c, double *r) {
    A(1) fnv_input_control((int)num(&a[0]), 2, 1);
    return 1;
}
static int c_enable(const FMECall *c, double *r) {
    A(1) fnv_input_control((int)num(&a[0]), 2, 0);
    return 1;
}
static int c_iskeydisabled(const FMECall *c, double *r) {
    A(1) *r = fnv_input_disabled((int)num(&a[0]));
    return 1;
}
static int c_nummouse(const FMECall *c, double *r) {
    (void)c;
    int n = 0;
    for (int k = 256; k < 264; k++)
        n += key_down(k);
    *r = n;
    return 1;
}
static int c_mousepress(const FMECall *c, double *r) {
    A(1) int want = (int)num(&a[0]);
    *r = -1;
    for (int k = 256; k < 264; k++)
        if (key_down(k) && want-- == 0) {
            *r = k;
            break;
        }
    return 1;
}
static int c_iskeypressed2(const FMECall *c, double *r) {
    A(2) *r = fme_key_state((int)num(&a[0]), a[1].type == FME_PARAM_ABSENT ? 1 : (int)num(&a[1]));
    return 1;
}

// ---- game controls (forward, attack, pip-boy...: 28 of them) ----
// Controls (Main::GetControls) holds the bindings at +0x1b94: per device (0 keyboard, 1 mouse, 2 joystick,
// 3 controller) one byte per control, 0xff for none. Controls::GetUserAction(control, state) reads one the way the
// game does. A disabled control is its key and mouse button disabled, as DisableKey would.
#define FNV_OSGLOBALS 0x011dea0cu
#define FNV_GET_CONTROLS 0x00877720u   // Main::GetControls (thiscall)
#define FNV_USER_ACTION 0x00a24660u    // Controls::GetUserAction(control, state) (thiscall)
#define FNV_FORCE_ACTION 0x00a24280u   // Controls::ForceUserAction(control) (thiscall)
static uint32_t controls(void) {
    uint32_t g = rds32(FNV_OSGLOBALS);
    return g ? fx->call_this(FNV_GET_CONTROLS, g, 0, NULL) : 0;
}
static int bind_of(int ctl, int device) {
    uint32_t cs = controls();
    return cs && ctl >= 0 && ctl < 28 ? rds8(cs + 0x1b94 + 28u * (uint32_t)device + (uint32_t)ctl) : 0xff;
}
static uint8_t ctl_off[28];
static void ctl_apply(int ctl) {
    int k = bind_of(ctl, 0), m = bind_of(ctl, 1);
    if (k != 0xff) fnv_input_control(k, 2, ctl_off[ctl]);
    if (m < 8) fnv_input_control(256 + m, 2, ctl_off[ctl]);
}
static int c_getcontrol(const FMECall *c, double *r) {
    A(2) int k = bind_of((int)num(&a[0]), 0);
    *r = k == 0xff ? -1 : k;
    return 1;
}
static int c_getaltcontrol(const FMECall *c, double *r) {
    A(1) int m = bind_of((int)num(&a[0]), 1);
    *r = m == 0xff ? -1 : 256 + m;
    return 1;
}
int fme_control_pressed(int ctl) {
    if (!fx) fx = fme_api();
    uint32_t cs = controls();
    if (!cs || ctl < 0 || ctl > 30) return 0;
    uint32_t ua[2] = {(uint32_t)ctl, 0};
    if ((int32_t)fx->call_this(FNV_USER_ACTION, cs, 2, ua) > 0) return 1;
    int k = bind_of(ctl, 0);
    return k != 0xff && fme_key_down(k);
}
static int c_iscontrolpressed(const FMECall *c, double *r) {
    A(2) *r = fme_control_pressed((int)num(&a[0]));
    return 1;
}
static int c_disablecontrol(const FMECall *c, double *r) {
    A(2) int ctl = (int)num(&a[0]);
    if (ctl >= 0 && ctl < 28) {
        ctl_off[ctl] = 1;
        ctl_apply(ctl);
    }
    return 1;
}
static int c_enablecontrol(const FMECall *c, double *r) {
    A(2) int ctl = (int)num(&a[0]);
    if (ctl >= 0 && ctl < 28) {
        ctl_off[ctl] = 0;
        ctl_apply(ctl);
    }
    return 1;
}
static int c_iscontroldisabled(const FMECall *c, double *r) {
    A(1) int ctl = (int)num(&a[0]);
    *r = ctl >= 0 && ctl < 28 && ctl_off[ctl];
    return 1;
}
static int c_tapcontrol(const FMECall *c, double *r) {
    A(1) int ctl = (int)num(&a[0]), k = bind_of(ctl, 0), m = bind_of(ctl, 1);
    if (k != 0xff)
        fnv_input_control(k, 1, 1);
    else if (m < 8)
        fnv_input_control(256 + m, 1, 1);
    return 1;
}
void fme_control_hold(int ctl, int on) {
    if (!fx) fx = fme_api();
    int k = bind_of(ctl, 0), m = bind_of(ctl, 1);
    if (k != 0xff)
        fnv_input_control(k, 0, on);
    else if (m < 8)
        fnv_input_control(256 + m, 0, on);
}
static int c_holdcontrol(const FMECall *c, double *r) {
    A(1) fme_control_hold((int)num(&a[0]), 1);
    return 1;
}
static int c_releasecontrol(const FMECall *c, double *r) {
    A(1) fme_control_hold((int)num(&a[0]), 0);
    return 1;
}
static uint8_t custom_ctl[264];
static int c_iscontrol(const FMECall *c, double *r) {   // is this key bound to a control
    A(1) int key = (int)num(&a[0]);
    for (int i = 0; i < 28 && !*r; i++)
        if (bind_of(i, 0) == key || (key >= 256 && bind_of(i, 1) == key - 256)) *r = 1;
    if (!*r && key >= 0 && key < 264 && custom_ctl[key]) *r = 2;
    return 1;
}

// SetControl / SetAltControl: the binding bytes (keyboard: a DirectInput scan code; mouse: the button, code - 256)
static void ctl_bind(int ctl, int device, int v) {
    uint32_t cs = controls();
    if (!cs || ctl < 0 || ctl >= 28) return;
    int was_off = ctl_off[ctl];
    if (was_off) {
        ctl_off[ctl] = 0;
        ctl_apply(ctl);
    }   // the old key no longer blocked
    wrs8(cs + 0x1b94 + 28u * (uint32_t)device + (uint32_t)ctl, (uint8_t)v);
    if (was_off) {
        ctl_off[ctl] = 1;
        ctl_apply(ctl);
    }
}
static int c_setcontrol(const FMECall *c, double *r) {
    A(3) int k = (int)num(&a[1]);
    if (k >= 0 && k < 256) ctl_bind((int)num(&a[0]), 0, k);
    return 1;
}
static int c_setaltcontrol(const FMECall *c, double *r) {
    A(2) int k = (int)num(&a[1]);
    if (k >= 256 && k < 264) ctl_bind((int)num(&a[0]), 1, k - 256);
    return 1;
}
// custom_ctl: SetIsControl: keys a mod uses as its own controls (IsControl answers 2)
static int c_setiscontrol(const FMECall *c, double *r) {
    A(2) int k = (int)num(&a[0]);
    if (k >= 0 && k < 264) custom_ctl[k] = num(&a[1]) != 0;
    return 1;
}

// ---- hotkeys 1-8: an ExtraHotKey (key 0-7) on one of the player's stacks' extra lists ----
#define FNV_X_GETHOTKEY 0x0042de90u   // ExtraDataList::GetHotKey (thiscall): the key or -1
#define FNV_X_SETHOTKEY 0x0042dde0u   // ExtraDataList::SetHotKey(char) (thiscall)
#define FNV_X_REMHOTKEY 0x0042dec0u   // ExtraDataList::RemoveHotKey (thiscall)
#define FNV_X_CTOR 0x00410360u        // ExtraDataList::ExtraDataList (thiscall)
#define FNV_X_SETCOUNT 0x00419ad0u    // ExtraDataList::SetCount(short) (thiscall)
#define FNV_X_GET 0x00410220u         // BaseExtraList::GetExtraData(type) (thiscall)
static uint32_t player_inv(void) {
    uint32_t pc = fx->lookup_form(0x14);
    if (!pc) return 0;
    uint32_t t = 0x15, x = fx->call_this(FNV_X_GET, pc + 0x44, 1, &t);
    return x ? rds32(x + 0xc) : 0;
}
typedef int (*hk_fn)(uint32_t stack, uint32_t xlist, void *ctx);
static void each_list(hk_fn f, void *ctx) {
    uint32_t ic = player_inv();
    if (!ic) return;
    for (uint32_t n = rds32(ic); n; n = rds32(n + 4)) {
        uint32_t e = rds32(n);
        if (!e) continue;
        for (uint32_t m = rds32(e); m; m = rds32(m + 4)) {
            uint32_t l = rds32(m);
            if (l && f(e, l, ctx)) return;
        }
    }
}
typedef struct {
    int key;
    uint32_t obj;
} HkQ;
static int hk_find(uint32_t e, uint32_t l, void *x) {
    HkQ *q = x;
    if ((int)(int8_t)fx->call_this(FNV_X_GETHOTKEY, l, 0, NULL) == q->key) {
        q->obj = rds32(e + 8);
        return 1;
    }
    return 0;
}
static int hk_clear(uint32_t e, uint32_t l, void *x) {
    (void)e;
    if ((int)(int8_t)fx->call_this(FNV_X_GETHOTKEY, l, 0, NULL) == *(int *)x)
        fx->call_this(FNV_X_REMHOTKEY, l, 0, NULL);
    return 0;
}
static int c_gethotkey(const FMECall *c, double *r) {
    A(1) HkQ q = {(int)num(&a[0]) - 1, 0};
    if (q.key >= 0 && q.key < 8) each_list(hk_find, &q);
    ret_form(r, q.obj);
    if (fx->is_console()) fx->console_print("GetHotkeyItem >> %08X", q.obj ? FORM_ID(q.obj) : 0);
    return 1;
}
static int c_clearhotkey(const FMECall *c, double *r) {
    A(1) int k = (int)num(&a[0]) - 1;
    if (k >= 0 && k < 8) each_list(hk_clear, &k);
    return 1;
}
static int c_sethotkey(const FMECall *c, double *r) {   // hotkey, item in the player's inventory
    A(2) int k = (int)num(&a[0]) - 1;
    uint32_t item = a[1].u;
    if (k < 0 || k > 7 || !item) return 1;
    each_list(hk_clear, &k);
    uint32_t ic = player_inv();
    if (!ic) return 1;
    for (uint32_t n = rds32(ic); n; n = rds32(n + 4)) {
        uint32_t e = rds32(n);
        if (!e || rds32(e + 8) != item) continue;
        for (uint32_t m = rds32(e); m; m = rds32(m + 4))   // an item has one hotkey: its others go (as the game's own)
            if (rds32(m) && (int)(int8_t)fx->call_this(FNV_X_GETHOTKEY, rds32(m), 0, NULL) >= 0)
                fx->call_this(FNV_X_REMHOTKEY, rds32(m), 0, NULL);
        uint32_t node = rds32(e), list = node ? rds32(node) : 0;
        if (!list) {   // no extra list yet: one for the stack's items, as the game's own SetHotKeyItem makes
            list = gcalloc(1, 0x20);
            fx->call_this(FNV_X_CTOR, list, 0, NULL);
            int cnt = (int32_t)rds32(e + 4);
            if (cnt > 1) {
                uint32_t s16 = (uint32_t)cnt;
                fx->call_this(FNV_X_SETCOUNT, list, 1, &s16);
            }
            if (!node) {
                node = gcalloc(1, 8);
                wrs32(e, node);
            }
            wrs32(node, list);
        }
        uint32_t kk = (uint32_t)k;
        fx->call_this(FNV_X_SETHOTKEY, list, 1, &kk);
        *r = 1;
        break;
    }
    return 1;
}

FMEExecute nvse_input_lookup(const char *name) {
    fx = fme_api();
    static const struct {
        const char *n;
        FMEExecute f;
    } t[] = {
        {"GetControl", c_getcontrol},
        {"GetAltControl", c_getaltcontrol},
        {"IsControlPressed", c_iscontrolpressed},
        {"DisableControl", c_disablecontrol},
        {"EnableControl", c_enablecontrol},
        {"IsControlDisabled", c_iscontroldisabled},
        {"TapControl", c_tapcontrol},
        {"HoldControl", c_holdcontrol},
        {"ReleaseControl", c_releasecontrol},
        {"IsControl", c_iscontrol},
        {"SetControl", c_setcontrol},
        {"SetAltControl", c_setaltcontrol},
        {"SetIsControl", c_setiscontrol},
        {"GetHotkeyItem", c_gethotkey},
        {"SetHotkeyItem", c_sethotkey},
        {"ClearHotkey", c_clearhotkey},
        {"ListAddForm", c_list_add},
        {"ListAddReference", c_list_addref},
        {"ListRemoveNthForm", c_list_remove_nth},
        {"ListRemoveForm", c_list_remove},
        {"ListReplaceNthForm", c_list_replace_nth},
        {"ListReplaceForm", c_list_replace},
        {"ListClear", c_list_clear},
        {"IsRefInList", c_isrefinlist},
        {"TapKey", c_tap},
        {"HoldKey", c_hold},
        {"ReleaseKey", c_release},
        {"DisableKey", c_disable},
        {"EnableKey", c_enable},
        {"MenuTapKey", c_tap},
        {"MenuHoldKey", c_hold},
        {"MenuReleaseKey", c_release},
        {"IsKeyDisabled", c_iskeydisabled},
        {"GetNumMouseButtonsPressed", c_nummouse},
        {"GetMouseButtonPress", c_mousepress},
        {"IsKeyPressed", c_iskeypressed2},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, name)) return t[i].f;
    return NULL;
}
