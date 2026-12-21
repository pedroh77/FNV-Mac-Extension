// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// FME: kNVSE's interface, written again for this port. kNVSE (by korri123, GPL-3.0, https://github.com/korri123/kNVSE)
// replaces actors' animations with KF files from Data\Meshes\AnimGroupOverride and gives scripts commands to play and
// query animations. Mods expect three things of it, and this file gives them in its own code:
//   - its folders and JSON files: animation packs drop KF files under AnimGroupOverride and they play in place of the
//     game's own (conditional subfolders, variants played at random or in order, JSON conditions and priorities);
//   - its script commands at its opcodes (base 0x3920, the order kNVSE registers them in) with its parameter types,
//     and the plugin itself as "kNVSE", version 46, for IsPluginInstalled / GetPluginVersion / PluginVersion;
//   - its text keys in KF files (Script:, scriptLine:, SoundPath:) and its events for SetEventHandler
//     (kNVSE:OnMoveFlagsChange, kNVSE:OnSneak ... kNVSE:OnTurnRightEnd, and the three below at fme_knvse_transition).
// kNVSE's documentation and source were read to learn those interfaces (names, opcodes, parameter types, folder and key
// conventions) and the game's own functions it calls. None of its code is copied or translated here. Some of its
// engine fixes are written here at the game sites kNVSE patches ("engine fixes", at the end): bFixIdleStrafing,
// bFixBlendAnimMultipliers, bFixLoopingReloads, bFixReloadStartAllowReloadTweak, bFixAimUpDownVariants,
// bFixWrongAnimName, bFixShortGaitBlend, bFixModReloadAnims, bFixBlendSamePriority,
// bFixEndKeyTimeShorterThanStopTime, bFixRootMotionAfterMovement, bFixAccumRootBlend, bFixWeaponStance and
// bFixAttackISTransition (the player's), bFixGaitSwitch, bFixMovementMorphKeys, bFixNPCLoopingReloads, and its blend smoothing (bBlendSmoothing,
// fBlendSmoothness, the noBlendSmoothing and noBlend text keys) with bFixBlendFromPose, bFixSpineBlendBug,
// bFixOverlappingBlends, bMovementTransitions (the player's _start / _stop clips, in the third person view) and
// bAimTransitions (the player's aim-in-the-sights _start / _stop clips), bFixWeaponParentSwitch and
// bEaseWeaponHolster; and the respectEndKey / respectTextKeys text keys with bFixWrongAKeyInRespectEndKeyAnim,
// bFixMissingPrnKey and bFixWrongPrnKey; and bJamAfterShot (off by default); and bFixWeaponHandBlend, reduced (the
// weapon blended relative to the hand the animations agree on, with the weaponSpace text keys; not its fix for sparse
// keys) and bKeepLeftHandOnWeapon (two-bone IK on the left arm). Also its commands (idle, weapon,
// priority, SetAnimTextKeys), additive animations, override KFs packed in the game's open BSA archives, and its
// script events kNVSE:InterceptPlayAnimGroup, kNVSE:InterceptStopSequence and kNVSE:OnActorUpdate. Every fix setting
// in kNVSE.ini changes something here. Its log levels (iConsoleLogLevel, iErrorLogLevel: kNVSE.log and the console)
// and bWeaponHandBlendDebugLog too, and its three exports for other plugins are C functions (fme_knvse.h).
//
// How an override plays: the game's AnimData chooses a sequence for an animation group and passes it to
// AnimData::TransitionToSequence (0x4949a0). hooks.txt runs fme_knvse_transition at the four calls kNVSE also takes
// (0x494989, 0x495e2a, 0x4956ff, 0x4973b4); it finds the override for that actor and group and puts its sequence in
// place of the game's. A KF is loaded once (ModelLoader::LoadKFModel) and attached to each actor's AnimData the first
// time it plays there (AnimData::LoadAnimation); the group's entry in the actor's animation map is put back as it was,
// so the game's own random picks never land on an override when its condition is false.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <pthread.h>
#include <fnmatch.h>
#include <zlib.h>
#include "rt32.h"
#include "fme.h"
#include "fme_arrays.h"
#include "fme_knvse.h"

const FMEInterface *fme_api(void);
uint32_t fme_str_new(const char *s, uint8_t mod);
uint32_t fme_script_from_source(const char *);
double fme_call_script_vals(uint32_t s, uint32_t id, uint32_t this_obj, const Val *args, int n);   // fme_expr.c
void fme_plugin_event(const char *name, uint32_t this_obj, const Val *args, int n);         // fme_expr.c
static const FMEInterface *fx;
static void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // logging (iConsoleLogLevel)
static void kerr(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // errors (iErrorLogLevel)

#define KNVSE_VERSION 46
#define FORM_ID(f) rds32((f) + 0xc)
#define FORM_TYPE(f) rds8((f) + 4)

// ---- the game ----
#define FNV_PLAYER 0x011dea3cu
#define FNV_DATA_HANDLER 0x011c3f2cu
#define FNV_MODEL_LOADER 0x011c3b3cu        // ModelLoader*
#define FNV_LOAD_KF 0x004471c0u             // ModelLoader::LoadKFModel(path) -> KFModel* (thiscall)
#define FNV_ANIM_LOAD 0x00490500u           // AnimData::LoadAnimation(KFModel*, bool) (thiscall)
#define FNV_ANIM_PLAY_GROUP 0x00494740u     // AnimData::PlayGroup(group, flags, loop, sequence type) (thiscall)
#define FNV_ANIM_ACTOR_GROUP 0x00897910u    // Actor::GetAnimGroupId(group, weapon info, false, anim data) (thiscall)
#define FNV_MAP_LOOKUP 0x0049c390u          // NiTPointerMap<AnimSequenceBase*>::Lookup(key, &out) (thiscall)
#define FNV_MGR_LOOKUP 0x0047a520u          // NiControllerManager::GetSequenceByName(&name) (thiscall)
#define FNV_MGR_ACTIVATE 0x0047aab0u        // NiControllerManager::ActivateSequence(seq, prio, startOver, weight, easeIn, sync)
#define FNV_MGR_DEACTIVATE 0x0047b220u      // NiControllerManager::DeactivateSequence(seq, easeOut)
#define FNV_MGR_CROSSFADE 0x00a2e280u       // NiControllerManager::CrossFade(src, dst, blend, prio, startOver, weight, sync)
#define FNV_MGR_BLEND_FROM_POSE 0x00a2f800u // NiControllerManager::BlendFromPose(seq, destFrame, duration, prio, sync)
#define FNV_SEQ_START_BLEND 0x00a350d0u     // NiControllerSequence::StartBlend(dst, dur, destFrame, prio, srcW, dstW, sync)
#define FNV_AUDIO 0x011f6d98u               // BSAudioManager
#define FNV_SOUND_BY_PATH 0x00ad7480u       // BSAudioManager::GetSoundHandleByFilePath(&handle, path, flags, 0) (thiscall)
#define FNV_SOUND_PLAY 0x00ad8830u          // BSSoundHandle::Play(flag) (thiscall)
#define FNV_SOUND_FOLLOW 0x00ad8f20u        // BSSoundHandle::SetObjectToFollow(node) (thiscall)
#define FNV_GROUP_INFO 0x011977d8u          // the animation groups: 245 of {name, ..., sequence type +8, key type +0xc}
#define FNV_MOVE_NAMES 0x01197798u          // "Sneak", "Swim", "Fly"
#define FNV_HAND_NAMES 0x011977a8u          // "H2H" ... "1LM": hand types 1 to 11
#define NI_RTTI_CONTROLLER_MANAGER 0x011f36acu
enum { NGROUPS = 245, GI_SIZE = 0x24 };
// AnimData: actor +4, group ids [8] +0x4c, time passed +0xd0, controller manager +0xd8, group map +0xdc,
// sequences playing [8] +0xe0, movement speed +0x10c
#define AD_ACTOR(ad) rds32((ad) + 4)
#define AD_MGR(ad) rds32((ad) + 0xd8)
#define AD_MAP(ad) rds32((ad) + 0xdc)
// NiControllerSequence: name +8, text keys +0x20, cycle +0x24, frequency +0x28, begin/end key time +0x2c/+0x30,
// last scaled time +0x3c, state +0x44, offset +0x48, dest frame +0x54; BSAnimGroupSequence: TESAnimGroup* +0x74 (in this exe)
// (its group id at +0x10)
#define SEQ_NAME(s) ((const char *)gp(rds32((s) + 8)))
// NiControllerSequence is 0x74 bytes: +0x74 is read only from a BSAnimGroupSequence (by its vtable), else it would be
// the next heap block's first word
#define BS_ANIM_GROUP_SEQ_VTBL 0x0101de3cu
static inline uint32_t seq_anim_group(uint32_t s) {   // its TESAnimGroup, 0 for a plain sequence
    return s >= 0x10000 && rds32(s) == BS_ANIM_GROUP_SEQ_VTBL ? rds32(s + 0x74) : 0;
}
static inline unsigned SEQ_GROUP(uint32_t s) {   // a BSAnimGroupSequence's group id; 0xffff for a plain sequence
    uint32_t g = seq_anim_group(s);
    return g >= 0x10000 && g < 0xF0000000u ? rds16(g + 0x10) : 0xffffu;
}
#define KF_GROUP(kf) (rds32((kf) + 8) >= 0x10000 ? rds16(rds32((kf) + 8) + 0x10) : 0xffffu)   // KFModel's TESAnimGroup

static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static uint32_t player(void) {
    return rds32(FNV_PLAYER);
}
static int is_actor(uint32_t r) {
    return r >= 0x10000 && (FORM_TYPE(r) == 0x3b || FORM_TYPE(r) == 0x3c);
}
static uint32_t base_of(uint32_t r) {
    return r ? rds32(r + 0x20) : 0;
}
static uint32_t anim_data_3rd(uint32_t actor) {
    if (!is_actor(actor)) return 0;
    // the process keeps the third-person anim data (its virtual 0x6E); the actor's own getter
    // answers with the player's current view, first person included
    uint32_t proc = rds32(actor + 0x68);
    if (proc) {
        uint32_t ad = fx->call_this(rds32(rds32(proc) + 0x1b8), proc, 0, NULL);
        if (ad) return ad;
    }
    if (actor == player()) return 0;
    return fx->call_this(rds32(rds32(actor) + 0x1e4), actor, 0, NULL);
}
static uint32_t anim_data_1st(void) {
    uint32_t p = player();
    return p ? rds32(p + 0x690) : 0;
}
static int player_in_1st(void) {
    uint32_t p = player();
    return p && !rds8(p + 0x64c);
}
// the anim data a command means: -1 the player's current view, 1 first person, 0 third (NPCs: always theirs)
static uint32_t anim_data(uint32_t actor, int fp) {
    if (actor && actor == player()) {
        if (fp < 0) fp = player_in_1st();
        if (fp) return anim_data_1st();
    }
    return anim_data_3rd(actor);
}
static int ad_is_1st(uint32_t ad) {
    return ad && ad == anim_data_1st();
}
// the weapon in the actor's hands: the middle-high process keeps its inventory entry at +0x114 (base form at +8)
static uint32_t weapon_info(uint32_t actor) {
    uint32_t proc = actor ? rds32(actor + 0x68) : 0;
    if (!proc || rds32(proc + 0x28) > 1) return 0;
    return rds32(proc + 0x114);
}
static uint32_t weapon_of(uint32_t actor) {
    uint32_t wi = weapon_info(actor);
    return wi ? rds32(wi + 8) : 0;
}
uint8_t fme_weapon_mod_flags(uint32_t actor) {
    uint32_t wi = weapon_info(actor), list = wi ? rds32(wi) : 0;
    for (uint32_t n = list; n; n = rds32(n + 4)) {   // the entry's extra data lists
        uint32_t xl = rds32(n);
        if (!xl) continue;
        uint32_t type = 0x8d, x = fx->call_this(0x00410220u, xl, 1, &type);   // BaseExtraList::GetByType
        if (x) return rds8(x + 0xc);
    }
    return 0;
}
static uint32_t race_of(uint32_t actor) {
    uint32_t b = base_of(actor);
    return b && FORM_TYPE(b) == 0x2a ? rds32(b + 0x110) : 0;
}
static int is_female(uint32_t actor) {
    uint32_t b = base_of(actor);
    return b && FORM_TYPE(b) == 0x2a && (rds32(b + 0x34) & 1);
}
static int is_human(uint32_t actor) {
    uint32_t b = base_of(actor);
    return b && FORM_TYPE(b) == 0x2a;
}
// crippled legs: LeftMobilityCondition (29) or RightMobilityCondition (30) at 0
static int legs_hurt(uint32_t actor) {
    uint32_t avo = actor + 0xa4;
    for (uint32_t av = 29; av <= 30; av++) {
        uint32_t a[1] = {av};
        // ActorValueOwner::GetActorValueInt (virtual 2): the integer value in eax
        if ((int32_t)fx->call_this(rds32(rds32(avo) + 8), avo, 1, a) <= 0) return 1;
    }
    return 0;
}

// ---- plugins (the data handler's loaded files) ----
static int mod_count(void) {
    uint32_t d = rds32(FNV_DATA_HANDLER);
    return d ? (int)rds32(d + 0x218) : 0;
}
static const char *mod_name(int i) {
    uint32_t d = rds32(FNV_DATA_HANDLER), f = d && i >= 0 && i < 255 ? rds32(d + 0x21c + 4u * (uint32_t)i) : 0;
    return f ? (const char *)gp(f + 0x20) : NULL;
}
static int mod_index(const char *name) {
    for (int i = 0, n = mod_count(); i < n; i++) {
        const char *m = mod_name(i);
        if (m && !strcasecmp(m, name)) return i;
    }
    return -1;
}

// ---- animation groups ----
static char group_names[NGROUPS][40], move_names[3][8], hand_names[11][8];
static int groups_ready;
static void groups_init(void) {
    if (groups_ready) return;
    for (int i = 0; i < NGROUPS; i++) {
        const char *n = gp(rds32(FNV_GROUP_INFO + GI_SIZE * (uint32_t)i));
        snprintf(group_names[i], sizeof group_names[i], "%s", n ? n : "");
    }
    for (int i = 0; i < 3; i++)
        snprintf(move_names[i], sizeof move_names[i], "%s", (const char *)gp(rds32(FNV_MOVE_NAMES + 4u * (uint32_t)i)));
    for (int i = 0; i < 11; i++)
        snprintf(hand_names[i], sizeof hand_names[i], "%s", (const char *)gp(rds32(FNV_HAND_NAMES + 4u * (uint32_t)i)));
    groups_ready = 1;
}
static int group_seq_type(unsigned base) {
    return base < NGROUPS ? (int)rds32(FNV_GROUP_INFO + GI_SIZE * base + 8) : -1;
}
static int group_named(const char *s) {
    for (int i = 0; i < NGROUPS; i++)
        if (group_names[i][0] && !strcasecmp(group_names[i], s)) return i;
    return -1;
}
static int starts_ci(const char *s, const char *p) {
    return !strncasecmp(s, p, strlen(p));
}
// "2hrreloadp" -> the full group id (group | hand << 8 | move << 12 | power armor << 15); -1 when it is no group
static int group_of_stem(const char *stem) {
    groups_init();
    int best = -1;
    size_t best_pre = 0;
    for (int m = 0; m <= 3; m++)
        for (int order = 0; order < 2; order++)
            for (int pa = 0; pa <= 1; pa++)
                for (int h = 0; h <= 11; h++) {
                    if (!pa && order) continue;
                    char pre[32];
                    const char *mv = m ? move_names[m - 1] : "", *hd = h ? hand_names[h - 1] : "";
                    if (order)
                        snprintf(pre, sizeof pre, "pa%s%s", mv, hd);
                    else
                        snprintf(pre, sizeof pre, "%s%s%s", mv, pa ? "pa" : "", hd);
                    if (!starts_ci(stem, pre)) continue;
                    int g = group_named(stem + strlen(pre));
                    if (g < 0) continue;
                    if (best < 0 || strlen(pre) > best_pre) {
                        best = g | h << 8 | m << 12 | pa << 15;
                        best_pre = strlen(pre);
                    }
                }
    return best;
}
static int is_up_down(unsigned base, int *pair) {   // "AimUp" -> its group without Up / Down
    const char *n = group_names[base & 0xff];
    size_t l = strlen(n);
    char b[40];
    if (l > 2 && !strcasecmp(n + l - 2, "up")) {
        snprintf(b, sizeof b, "%.*s", (int)(l - 2), n);
    } else if (l > 4 && !strcasecmp(n + l - 4, "down")) {
        snprintf(b, sizeof b, "%.*s", (int)(l - 4), n);
    } else
        return 0;
    *pair = group_named(b);
    return *pair >= 0;
}

// ---- paths: KF paths as the game names them, relative to Data\Meshes, backslashes, lower case ----
static void norm_path(char *s) {
    for (; *s; s++) {
        if (*s == '/') *s = '\\';
        *s = (char)tolower((unsigned char)*s);
    }
}
static const char *base_name(const char *p) {
    const char *b = p;
    for (const char *q = p; *q; q++)
        if (*q == '\\' || *q == '/') b = q + 1;
    return b;
}
// a folder or file under the game folder, every part matched without regard to case; 0 when it isn't there
static int find_ci(const char *rel, char *out, size_t n) {
    snprintf(out, n, "%s", rt_game_dir);
    char parts[1024];
    snprintf(parts, sizeof parts, "%s", rel);
    for (char *save = NULL, *part = strtok_r(parts, "/\\", &save); part; part = strtok_r(NULL, "/\\", &save)) {
        DIR *d = opendir(out);
        if (!d) return 0;
        struct dirent *e;
        int hit = 0;
        while ((e = readdir(d)))
            if (!strcasecmp(e->d_name, part)) {
                size_t l = strlen(out);
                snprintf(out + l, n - l, "/%s", e->d_name);
                hit = 1;
                break;
            }
        closedir(d);
        if (!hit) return 0;
    }
    return 1;
}
static int is_dir(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

// ---- the registry: sets of KF files and who they are for ----
enum { C_NONE, C_MALE, C_FEMALE, C_HUMAN, C_HURT, C_MOD1, C_MOD2, C_MOD3 };
enum { K_NORMAL, K_START, K_STOP, K_PARTIAL, K_AMMO_SWAP, K_ADDITIVE, K_CUSTOM };
typedef struct {
    char *path;      // relative to Data\Meshes
    int group;       // full group id; -1: matched by file name (idles)
    uint8_t cond, kind, off;
} KFile;
typedef struct {
    char src[200];   // where it came from: "folder" path, "script", a JSON file
    int fp;          // 1: the player's first person skeleton
    int enabled, poll, match_base, ordered;
    int cls, prio, seq;   // ranking: class (3 script, 2 JSON, 1 folder), priority, registration order
    uint32_t cond_form;   // a user function (script registrations)
    uint32_t cond_script; // a compiled JSON condition
    char *cond_text;
    KFile *f;
    int nf, cap;
} Set;
enum { T_FORM, T_MOD, T_ALL };
typedef struct {
    uint8_t kind;
    uint32_t key;   // form id / mod index
    int set;
} Entry;
static Set *sets;
static int nsets, capsets;
static Entry *entries;
static int nentries, capentries;
static int seq_counter;
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static int scanned;
// kNVSE_overrides.json: sources and files the player turned off
static char **disabled_src, **disabled_files;
static int ndisabled_src, ndisabled_files;

static int new_set(const char *src, int fp, int cls) {
    if (nsets == capsets) {
        capsets = capsets ? capsets * 2 : 64;
        sets = realloc(sets, sizeof *sets * (size_t)capsets);
    }
    Set *s = &sets[nsets];
    memset(s, 0, sizeof *s);
    snprintf(s->src, sizeof s->src, "%s", src);
    norm_path(s->src);
    s->fp = fp;
    s->enabled = 1;
    s->cls = cls;
    s->seq = ++seq_counter;
    for (int i = 0; i < ndisabled_src; i++)
        if (!strcasecmp(disabled_src[i], s->src)) s->enabled = 0;
    return nsets++;
}
static void add_entry(int kind, uint32_t key, int set) {
    for (int i = 0; i < nentries; i++)
        if (entries[i].kind == kind && entries[i].key == key && entries[i].set == set) return;
    if (nentries == capentries) {
        capentries = capentries ? capentries * 2 : 256;
        entries = realloc(entries, sizeof *entries * (size_t)capentries);
    }
    entries[nentries++] = (Entry){(uint8_t)kind, key, set};
}
static void set_add_file(Set *s, const char *rel, uint8_t cond) {
    char path[600];
    snprintf(path, sizeof path, "%s", rel);
    norm_path(path);
    const char *bn = base_name(path);
    size_t l = strlen(bn);
    if (l < 4 || strcasecmp(bn + l - 3, ".kf")) return;
    char stem[200];
    snprintf(stem, sizeof stem, "%.*s", (int)(l - 3), bn);
    uint8_t kind = K_NORMAL;
    if (strstr(stem, "__"))
        kind = K_CUSTOM;
    else if (strstr(stem, "_start"))
        kind = K_START;
    else if (strstr(stem, "_stop"))
        kind = K_STOP;
    else if (strstr(stem, "_ammo_swap"))
        kind = K_AMMO_SWAP;
    else if (strstr(stem, "_partial"))
        kind = K_PARTIAL;
    else if (l > 12 && !strcmp(stem + strlen(stem) - 9, "_additive"))
        kind = K_ADDITIVE;
    if (strstr(stem, "_order_")) s->ordered = 1;
    char cut[200];
    snprintf(cut, sizeof cut, "%s", stem);
    cut[strcspn(cut, "_ ")] = 0;
    int g = group_of_stem(cut);
    if (s->nf == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->f = realloc(s->f, sizeof *s->f * (size_t)s->cap);
    }
    KFile *f = &s->f[s->nf++];
    f->path = strdup(path);
    f->group = g;
    f->cond = cond;
    f->kind = kind;
    f->off = 0;
    for (int i = 0; i < ndisabled_files; i++) {
        const char *d = disabled_files[i];
        if (starts_ci(d, "meshes\\")) d += 7;
        if (!strcasecmp(d, path)) f->off = 1;
    }
}
static int file_cmp(const void *a, const void *b) {
    return strcmp(((const KFile *)a)->path, ((const KFile *)b)->path);
}
// every KF under dir (an absolute host path), rel its path from Data\Meshes; cond: the conditional subfolder it's in
static void walk(Set *s, const char *dir, const char *rel, uint8_t cond, int depth) {
    DIR *d = opendir(dir);
    if (!d || depth > 8) {
        if (d) closedir(d);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char full[1200], r[700];
        snprintf(full, sizeof full, "%s/%s", dir, e->d_name);
        snprintf(r, sizeof r, "%s\\%s", rel, e->d_name);
        if (is_dir(full)) {
            static const char *cn[] = {"", "male", "female", "human", "hurt", "mod1", "mod2", "mod3"};
            uint8_t c = cond;
            for (int k = 1; k < 8; k++)
                if (!strcasecmp(e->d_name, cn[k])) c = (uint8_t)k;   // the innermost one counts (they don't stack)
            walk(s, full, r, c, depth + 1);
        } else
            set_add_file(s, r, cond);
    }
    closedir(d);
}
// ---- AnimGroupOverride inside BSA archives: the archives the game has open (its own, and each plugin's
// "Data\<plugin>*.bsa") are listed once; their files under meshes\animgroupoverride join the loose ones (a loose file of the same path wins,
// as the game loads it). KFs load through the game's model loader, which reads archives itself; JSON files are read
// from them here. BSA version 104: folder records {hash, count, offset} after the 36 byte header, then per folder its
// name (when flag 1) and file records {hash, size, offset}, then the file names (when flag 2). Flag 4: compressed by
// default (size bit 30 flips it), flag 0x100: each file's data starts with its path.
typedef struct {
    char *path;   // from Data\Meshes: "animgroupoverride\..."
    int bsa;
    uint32_t off, size;
    int comp;
} BsaFile;
static BsaFile *bfiles;
static int nbfiles, capbfiles, nbsa;
static char *bsa_host[64];
static uint32_t bsa_flagv[64];
static void bsa_read(const char *host) {
    FILE *f = fopen(host, "rb");
    if (!f) return;
    uint32_t h[9];
    if (fread(h, 4, 9, f) != 9 || memcmp(h, "BSA\0", 4) || h[1] != 104 || nbsa >= 64) {
        fclose(f);
        return;
    }
    uint32_t flags = h[3], nfold = h[4], nfile = h[5], lfile = h[7];
    if (!(flags & 1) || !(flags & 2) || nfold > 100000 || nfile > 1000000 || lfile > 64u << 20) {
        fclose(f);
        return;
    }
    int bi = nbsa;
    uint32_t *cnt = calloc(nfold, 4);
    fseek(f, (long)h[2], SEEK_SET);
    for (uint32_t i = 0; i < nfold; i++) {
        uint8_t r[16];
        if (fread(r, 1, 16, f) != 16) break;
        memcpy(&cnt[i], r + 8, 4);
    }
    typedef struct { char *folder; uint32_t size, off; } Rec;
    Rec *recs = calloc(nfile ? nfile : 1, sizeof *recs);
    uint32_t nr = 0;
    for (uint32_t i = 0; i < nfold; i++) {
        int l = fgetc(f);
        if (l <= 0) break;
        char name[256];
        if (fread(name, 1, (size_t)l, f) != (size_t)l) break;
        name[l - 1] = 0;
        int want = starts_ci(name, "meshes\\animgroupoverride");
        char *fold = want ? strdup(name + 7) : NULL;   // from Data\Meshes
        for (uint32_t k = 0; k < cnt[i] && nr < nfile; k++, nr++) {
            uint8_t r[16];
            if (fread(r, 1, 16, f) != 16) break;
            recs[nr].folder = fold;
            memcpy(&recs[nr].size, r + 8, 4);
            memcpy(&recs[nr].off, r + 12, 4);
        }
    }
    char *names = malloc(lfile + 1);
    if (names && fread(names, 1, lfile, f) == lfile) {
        names[lfile] = 0;
        char *q = names;
        for (uint32_t i = 0; i < nr && q < names + lfile; i++) {
            size_t l = strlen(q);
            if (recs[i].folder) {
                if (nbfiles == capbfiles) {
                    capbfiles = capbfiles ? capbfiles * 2 : 64;
                    bfiles = realloc(bfiles, sizeof *bfiles * (size_t)capbfiles);
                }
                char full[700];
                snprintf(full, sizeof full, "%s\\%s", recs[i].folder, q);
                bfiles[nbfiles++] = (BsaFile){strdup(full), bi, recs[i].off, recs[i].size & 0x3fffffffu,
                                              ((flags & 4) != 0) ^ ((recs[i].size & 0x40000000u) != 0)};
            }
            q += l + 1;
        }
    }
    free(names);
    free(recs);   // the folder names stay: files point at them... copied above, so they can go
    free(cnt);
    fclose(f);
    bsa_host[bi] = strdup(host);
    bsa_flagv[bi] = flags;
    nbsa++;
}
static void bsa_scan(void) {   // the archives the game has open: its list at 0x11f8160, nodes {archive, next}
    int before = nbfiles, seen = 0;
    for (uint32_t n = rds32(0x011f8160u); n && seen < 512; n = rds32(n + 4), seen++) {
        uint32_t ar = rds32(n);
        if (ar < 0x10000) continue;
        uint32_t nm = fx->call_this(rds32(rds32(ar) + 0x18), ar, 0, NULL);   // its path, "Data\x.bsa"
        if (nm < 0x10000) continue;
        char rel[600], host[1200];
        snprintf(rel, sizeof rel, "%s", (const char *)gp(nm));
        for (char *q = rel; *q; q++)
            if (*q == '\\') *q = '/';
        if (find_ci(rel, host, sizeof host)) bsa_read(host);
    }
    if (nbfiles > before) klog("%d files under AnimGroupOverride in the game's archives", nbfiles - before);
}
// a folder (from Data\Meshes) that has archived files under it
static int bsa_is_dir(const char *rel) {
    size_t l = strlen(rel);
    for (int i = 0; i < nbfiles; i++)
        if (!strncasecmp(bfiles[i].path, rel, l) && bfiles[i].path[l] == '\\') return 1;
    return 0;
}
// the names right under a folder: is_dir set for folders. Distinct, case ignored; returns how many
static int bsa_children(const char *rel, char **out, int *is_dir_out, int max) {
    size_t l = strlen(rel);
    int n = 0;
    for (int i = 0; i < nbfiles && n < max; i++) {
        const char *p = bfiles[i].path;
        if (strncasecmp(p, rel, l) || p[l] != '\\') continue;
        p += l + 1;
        const char *sl = strchr(p, '\\');
        size_t cl = sl ? (size_t)(sl - p) : strlen(p);
        int dup = 0;
        for (int k = 0; k < n && !dup; k++)
            dup = strlen(out[k]) == cl && !strncasecmp(out[k], p, cl);
        if (dup) continue;
        out[n] = strndup(p, cl);
        is_dir_out[n++] = sl != NULL;
    }
    return n;
}
// an archived file's bytes (NUL ended)
static char *bsa_file_text(const BsaFile *b) {
    FILE *f = fopen(bsa_host[b->bsa], "rb");
    if (!f) return NULL;
    char *raw = malloc((size_t)b->size + 1), *out = NULL;
    if (raw && !fseek(f, (long)b->off, SEEK_SET) && fread(raw, 1, b->size, f) == b->size) {
        uint32_t at = 0;
        if (bsa_flagv[b->bsa] & 0x100) at = 1u + (uint8_t)raw[0];
        if (b->comp && b->size >= at + 4) {
            uint32_t ul;
            memcpy(&ul, raw + at, 4);
            uLongf dl = ul;
            out = ul < (64u << 20) ? malloc((size_t)ul + 1) : NULL;
            if (out && uncompress((Bytef *)out, &dl, (Bytef *)raw + at + 4, b->size - at - 4) == Z_OK)
                out[dl] = 0;
            else
                free(out), out = NULL;
        } else if (at <= b->size) {
            out = malloc(b->size - at + 1);
            if (out) memcpy(out, raw + at, b->size - at), out[b->size - at] = 0;
        }
    }
    free(raw);
    fclose(f);
    return out;
}
static int set_has_file(const Set *s, const char *path) {
    for (int i = 0; i < s->nf; i++)
        if (!strcasecmp(s->f[i].path, path)) return 1;
    return 0;
}
// the archived KFs under rel (from Data\Meshes) into the set, as walk does the loose ones
static void bsa_walk(Set *s, const char *rel) {
    static const char *cn[] = {"", "male", "female", "human", "hurt", "mod1", "mod2", "mod3"};
    size_t l = strlen(rel);
    for (int i = 0; i < nbfiles; i++) {
        const char *p = bfiles[i].path;
        if (strncasecmp(p, rel, l) || p[l] != '\\' || set_has_file(s, p)) continue;
        uint8_t c = C_NONE;
        for (const char *q = p + l + 1, *sl; (sl = strchr(q, '\\')); q = sl + 1)
            for (int k = 1; k < 8; k++)
                if ((size_t)(sl - q) == strlen(cn[k]) && !strncasecmp(q, cn[k], (size_t)(sl - q))) c = (uint8_t)k;
        set_add_file(s, p, c);
    }
}
// a folder with _male and _1stperson: up to two sets. rel: from Data\Meshes. Returns how many sets it made.
static int load_folder(const char *rel, int cls, int prio, int out[2]) {
    int n = 0;
    for (int fp = 0; fp < 2; fp++) {
        char r[700], host[1200];
        snprintf(r, sizeof r, "Data\\Meshes\\%s\\%s", rel, fp ? "_1stperson" : "_male");
        char br[700];
        snprintf(br, sizeof br, "%s\\%s", rel, fp ? "_1stperson" : "_male");
        int loose = find_ci(r, host, sizeof host) && is_dir(host), packed = bsa_is_dir(br);
        if (!loose && !packed) continue;
        char src[400];
        snprintf(src, sizeof src, "%s", rel);
        int si = new_set(src, fp, cls);
        Set *s = &sets[si];
        s->prio = prio;
        char mr[700];
        snprintf(mr, sizeof mr, "%s\\%s", rel, fp ? "_1stperson" : "_male");
        if (loose) walk(s, host, mr, C_NONE, 0);
        if (packed) bsa_walk(s, mr);
        if (!s->nf) {
            nsets--;
            continue;
        }
        qsort(s->f, (size_t)s->nf, sizeof *s->f, file_cmp);
        out[n++] = si;
    }
    return n;
}

// ---- a small JSON reader (AnimGroupOverride\*.json, kNVSE_overrides.json) ----
typedef struct J {
    int t;   // 0 null, 1 bool, 2 number, 3 string, 4 array, 5 object
    double n;
    char *s;
    struct J *kid;   // array items / object values
    char **keys;
    int nkid;
} J;
static void jskip(const char **p) {
    while (**p && isspace((unsigned char)**p))
        (*p)++;
}
static char *jstr(const char **p) {
    char *o = malloc(strlen(*p) + 1), *w = o;
    (*p)++;
    while (**p && **p != '"') {
        if (**p == '\\' && (*p)[1]) {
            (*p)++;
            char c = **p;
            *w++ = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
        } else
            *w++ = **p;
        (*p)++;
    }
    if (**p) (*p)++;
    *w = 0;
    return o;
}
static int jparse(const char **p, J *o, int depth) {
    memset(o, 0, sizeof *o);
    jskip(p);
    if (depth > 32) return 0;
    if (**p == '"') {
        o->t = 3;
        o->s = jstr(p);
        return 1;
    }
    if (**p == '[' || **p == '{') {
        int obj = **p == '{';
        o->t = obj ? 5 : 4;
        (*p)++;
        for (;;) {
            jskip(p);
            if (**p == (obj ? '}' : ']')) {
                (*p)++;
                return 1;
            }
            char *key = NULL;
            if (obj) {
                if (**p != '"') return 0;
                key = jstr(p);
                jskip(p);
                if (**p != ':') {
                    free(key);
                    return 0;
                }
                (*p)++;
            }
            o->kid = realloc(o->kid, sizeof *o->kid * (size_t)(o->nkid + 1));
            o->keys = realloc(o->keys, sizeof *o->keys * (size_t)(o->nkid + 1));
            o->keys[o->nkid] = key;
            if (!jparse(p, &o->kid[o->nkid], depth + 1)) {
                o->nkid++;
                return 0;
            }
            o->nkid++;
            jskip(p);
            if (**p == ',') (*p)++;
        }
    }
    if (!strncmp(*p, "true", 4) || !strncmp(*p, "false", 5)) {
        o->t = 1;
        o->n = **p == 't';
        *p += o->n ? 4 : 5;
        return 1;
    }
    if (!strncmp(*p, "null", 4)) {
        *p += 4;
        return 1;
    }
    char *e;
    o->n = strtod(*p, &e);
    if (e == *p) return 0;
    o->t = 2;
    *p = e;
    return 1;
}
static void jfree(J *o) {
    for (int i = 0; i < o->nkid; i++) {
        jfree(&o->kid[i]);
        free(o->keys[i]);
    }
    free(o->kid);
    free(o->keys);
    free(o->s);
}
static J *jget(J *o, const char *k) {
    if (!o || o->t != 5) return NULL;
    for (int i = 0; i < o->nkid; i++)
        if (o->keys[i] && !strcasecmp(o->keys[i], k)) return &o->kid[i];
    return NULL;
}
static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    n = (long)fread(b, 1, (size_t)n, f);
    b[n] = 0;
    fclose(f);
    return b;
}

// a JSON condition: "expr" or several lines (%r) that call SetFunctionValue themselves
static uint32_t compile_condition(const char *text, const char *where) {
    char body[2048], src[2600];
    size_t o = 0;
    for (const char *p = text; *p && o < sizeof body - 2; p++) {
        if (p[0] == '%' && (p[1] == 'r' || p[1] == 'R')) {
            body[o++] = '\n';
            p++;
        } else if (p[0] == '%' && (p[1] == 'q' || p[1] == 'Q')) {
            body[o++] = '"';
            p++;
        } else
            body[o++] = *p;
    }
    body[o] = 0;
    if (strchr(body, '\n'))
        snprintf(src, sizeof src, "scn kNVSECondition\nBegin Function {}\n%s\nEnd\n", body);
    else
        snprintf(src, sizeof src, "scn kNVSECondition\nBegin Function {}\nSetFunctionValue (%s)\nEnd\n", body);
    uint32_t s = fme_script_from_source(src);
    if (!s) kerr("the condition of %s didn't compile: %s", where, text);
    return s;
}
static uint32_t form_in_mod(int mod, const char *hex) {
    char *e;
    unsigned long v = strtoul(hex, &e, 16);
    if (e == hex || *e) return 0;
    return ((uint32_t)mod << 24) | ((uint32_t)v & 0xffffffu);
}
static void target_sets(int kind, uint32_t key, const int *si, int n) {
    for (int i = 0; i < n; i++)
        add_entry(kind, key, si[i]);
}
// a form, or a form list's forms (nested lists too)
static void target_form(uint32_t id, const int *si, int n, int depth) {
    uint32_t f = fx->lookup_form(id);
    if (f && FORM_TYPE(f) == 0x55 && depth < 8) {
        for (uint32_t node = f + 0x18; node; node = rds32(node + 4)) {
            uint32_t m = rds32(node);
            if (m) target_form(FORM_ID(m), si, n, depth + 1);
        }
        return;
    }
    target_sets(T_FORM, id, si, n);
}
static int json_file_cmp(const void *a, const void *b) {
    return strcasecmp(*(char *const *)a, *(char *const *)b);
}
static void load_json_text(char *text, const char *name, int file_rank);
static void load_json(const char *host, const char *name, int file_rank) {
    char *text = read_file(host);
    if (text) load_json_text(text, name, file_rank);
}
static void load_json_text(char *text, const char *name, int file_rank) {
    const char *p = text;
    J root;
    if (!jparse(&p, &root, 0) || root.t != 4) {
        kerr("%s isn't a JSON array of entries", name);
        jfree(&root);
        free(text);
        return;
    }
    for (int i = 0; i < root.nkid; i++) {
        J *e = &root.kid[i], *folder = jget(e, "folder"), *mod = jget(e, "mod"), *form = jget(e, "form"),
          *cond = jget(e, "condition"), *poll = jget(e, "pollCondition"), *prio = jget(e, "priority"),
          *mb = jget(e, "matchBaseAnimGroup");
        if (!folder || folder->t != 3) continue;
        int mi = -1;
        if (mod && mod->t == 3) {
            mi = mod_index(mod->s);
            if (mi < 0) continue;   // its plugin isn't loaded
        }
        char rel[600];
        snprintf(rel, sizeof rel, "AnimGroupOverride\\%s", folder->s);
        int si[2], n = load_folder(rel, 2, prio && prio->t == 2 ? (int)prio->n : 0, si);
        if (!n) {
            kerr("%s: folder %s has no _male or _1stperson KF files", name, folder->s);
            continue;
        }
        for (int k = 0; k < n; k++) {
            Set *s = &sets[si[k]];
            s->seq = file_rank * 10000 + i;   // ties: the JSON file's name, then the entry's place
            s->poll = poll && poll->t == 1 && poll->n;
            s->match_base = mb && mb->t == 1 && mb->n;
            if (cond && cond->t == 3 && cond->s[0]) {
                s->cond_text = strdup(cond->s);
                char where[300];
                snprintf(where, sizeof where, "%s entry %d", name, i + 1);
                s->cond_script = compile_condition(cond->s, where);
                if (!s->cond_script) s->enabled = 0;
            }
        }
        if (mi >= 0 && form) {
            J *list = form;
            int nf = form->t == 4 ? form->nkid : 1, bad = 0;
            for (int k = 0; k < nf; k++) {
                J *one = form->t == 4 ? &list->kid[k] : form;
                if (one->t != 3 || !form_in_mod(mi, one->s)) bad = 1;
            }
            if (bad) {   // a form id that isn't hex drops the whole entry
                kerr("%s entry %d: a form id isn't hexadecimal; entry skipped", name, i + 1);
                for (int k = 0; k < n; k++)
                    sets[si[k]].enabled = 0;
                continue;
            }
            for (int k = 0; k < nf; k++) {
                J *one = form->t == 4 ? &list->kid[k] : form;
                uint32_t id = form_in_mod(mi, one->s);
                if (fx->lookup_form(id))
                    target_form(id, si, n, 0);
                else
                    kerr("%s entry %d: %s isn't a form of %s", name, i + 1, one->s, mod->s);
            }
        } else
            target_sets(T_ALL, 0, si, n);
    }
    jfree(&root);
    free(text);
}
static void load_prefs(void) {
    char host[1200];
    if (!find_ci("Data/NVSE/Plugins/kNVSE_overrides.json", host, sizeof host)) return;
    char *text = read_file(host);
    if (!text) return;
    const char *p = text;
    J root;
    if (jparse(&p, &root, 0) && root.t == 5) {
        J *d = jget(&root, "disabled"), *df = jget(&root, "disabledFiles");
        for (int i = 0; d && d->t == 4 && i < d->nkid; i++)
            if (d->kid[i].t == 3) {
                disabled_src = realloc(disabled_src, sizeof(char *) * (size_t)(ndisabled_src + 1));
                char *s = strdup(d->kid[i].s);
                norm_path(s);
                if (!starts_ci(s, "animgroupoverride\\")) {
                    char *w = malloc(strlen(s) + 20);
                    sprintf(w, "animgroupoverride\\%s", s);
                    free(s);
                    s = w;
                }
                disabled_src[ndisabled_src++] = s;
            }
        for (int i = 0; df && df->t == 4 && i < df->nkid; i++)
            if (df->kid[i].t == 3) {
                disabled_files = realloc(disabled_files, sizeof(char *) * (size_t)(ndisabled_files + 1));
                char *s = strdup(df->kid[i].s);
                norm_path(s);
                disabled_files[ndisabled_files++] = s;
            }
    }
    jfree(&root);
    free(text);
}
// the whole AnimGroupOverride folder: plugin folders, form id folders in them, and the JSON files
static void scan(void) {
    groups_init();
    load_prefs();
    bsa_scan();
    char root[1200];
    int has_root = find_ci("Data/Meshes/AnimGroupOverride", root, sizeof root);
    if (!has_root && !nbfiles) {
        klog("no Data\\Meshes\\AnimGroupOverride folder");
        return;
    }
    if (!has_root) snprintf(root, sizeof root, "/nonexistent");
    char *names[4096];
    int nn = 0;
    DIR *d = has_root ? opendir(root) : NULL;
    struct dirent *e;
    while (d && (e = readdir(d)) && nn < 4096)
        if (e->d_name[0] != '.') names[nn++] = strdup(e->d_name);
    if (d) closedir(d);
    {   // the archived ones that aren't loose too
        char *bn[1024];
        int bd[1024], nb = bsa_children("animgroupoverride", bn, bd, 1024);
        for (int k = 0; k < nb; k++) {
            int dup = 0;
            for (int j = 0; j < nn && !dup; j++)
                dup = !strcasecmp(names[j], bn[k]);
            if (!dup && nn < 4096)
                names[nn++] = bn[k];
            else
                free(bn[k]);
        }
    }
    qsort(names, (size_t)nn, sizeof *names, json_file_cmp);   // alphabetical: later names win
    int files = 0, jsons = 0;
    for (int i = 0; i < nn; i++) {
        char full[1300], brel[700];
        snprintf(full, sizeof full, "%s/%s", root, names[i]);
        snprintf(brel, sizeof brel, "animgroupoverride\\%s", names[i]);
        size_t l = strlen(names[i]);
        if (!is_dir(full) && !bsa_is_dir(brel)) {
            if (l > 5 && !strcasecmp(names[i] + l - 5, ".json")) {
                struct stat st;
                if (!stat(full, &st))
                    load_json(full, names[i], ++jsons);
                else
                    for (int k = 0; k < nbfiles; k++)
                        if (!strcasecmp(bfiles[k].path, brel)) {
                            char *text = bsa_file_text(&bfiles[k]);
                            if (text) load_json_text(text, names[i], ++jsons);
                            break;
                        }
            }
            continue;
        }
        int mi = mod_index(names[i]);
        if (mi < 0) continue;   // a plugin folder whose plugin isn't loaded (or a JSON entry's folder)
        char rel[600];
        snprintf(rel, sizeof rel, "AnimGroupOverride\\%s", names[i]);
        int si[2], n = load_folder(rel, 1, 0, si);
        target_sets(T_MOD, (uint32_t)mi, si, n);
        char *subs[1024];
        int nsub = 0;
        DIR *sub = opendir(full);
        struct dirent *f;
        while (sub && (f = readdir(sub)) && nsub < 1024) {
            if (f->d_name[0] == '.' || f->d_name[0] == '_') continue;
            char fullsub[1500];
            snprintf(fullsub, sizeof fullsub, "%s/%s", full, f->d_name);
            if (is_dir(fullsub)) subs[nsub++] = strdup(f->d_name);
        }
        if (sub) closedir(sub);
        {
            char *bn[1024];
            int bd[1024], nb = bsa_children(brel, bn, bd, 1024);
            for (int k = 0; k < nb; k++) {
                int dup = !bd[k] || bn[k][0] == '_';
                for (int j = 0; j < nsub && !dup; j++)
                    dup = !strcasecmp(subs[j], bn[k]);
                if (!dup && nsub < 1024)
                    subs[nsub++] = bn[k];
                else
                    free(bn[k]);
            }
        }
        for (int si_ = 0; si_ < nsub; si_++) {
            struct { const char *d_name; } fs_ = {subs[si_]}, *f = &fs_;
            uint32_t id = form_in_mod(mi, f->d_name);
            if (!id) {
                kerr("AnimGroupOverride\\%s\\%s isn't a form id folder; skipped", names[i], f->d_name);
                continue;
            }
            if (!fx->lookup_form(id)) {
                kerr("AnimGroupOverride\\%s\\%s: no such form in %s", names[i], f->d_name, names[i]);
                continue;
            }
            char r2[800];
            snprintf(r2, sizeof r2, "%s\\%s", rel, f->d_name);
            int s2[2], n2 = load_folder(r2, 1, 0, s2);
            target_form(id, s2, n2, 0);
        }
        for (int si_ = 0; si_ < nsub; si_++)
            free(subs[si_]);
    }
    for (int i = 0; i < nsets; i++)
        files += sets[i].nf;
    for (int i = 0; i < nn; i++)
        free(names[i]);
    klog("%d override sets, %d KF files, %d JSON files, %d targets", nsets, files, jsons, nentries);
}
static void ensure_scanned(void) {
    if (scanned || mod_count() <= 0) return;
    pthread_mutex_lock(&reg_lock);
    if (!scanned) {
        scanned = 1;
        scan();
    }
    pthread_mutex_unlock(&reg_lock);
}

// ---- choosing ----
typedef struct {
    uint32_t ad;
    int set, group;
    uint16_t counter, last;
} Pick;
#define NPICKS 4096
static Pick picks[NPICKS];
static Pick *pick_slot(uint32_t ad, int set, int group) {
    uint32_t h = (ad * 2654435761u) ^ ((uint32_t)set * 40503u) ^ ((uint32_t)group * 97u);
    for (int i = 0; i < 64; i++) {
        Pick *p = &picks[(h + (uint32_t)i) % NPICKS];
        if (p->ad == ad && p->set == set && p->group == group) return p;
        if (!p->ad) {
            *p = (Pick){ad, set, group, 0, 0};
            return p;
        }
    }
    Pick *p = &picks[h % NPICKS];
    *p = (Pick){ad, set, group, 0, 0};
    return p;
}
static int cond_ok(uint8_t c, uint32_t actor, uint8_t modflags) {
    switch (c) {
    case C_NONE: return 1;
    case C_MALE: return !is_female(actor);
    case C_FEMALE: return is_female(actor);
    case C_HUMAN: return is_human(actor);
    case C_HURT: return legs_hurt(actor);
    case C_MOD1: return (modflags & 1) != 0;
    case C_MOD2: return (modflags & 2) != 0;
    case C_MOD3: return (modflags & 4) != 0;
    }
    return 0;
}
// condition results kept per (set, actor): conditions are scripts and run on the main thread only; the animation
// update runs on others too, which use the last answer and ask the main thread for a fresh one
typedef struct {
    int set;
    uint32_t actor;
    int8_t val;
    uint8_t want;
} CondCache;
#define NCOND 2048
static CondCache conds[NCOND];
static pthread_t main_thread;
static int main_known;
static int is_main(void) {
    return main_known && pthread_equal(pthread_self(), main_thread);
}
static int run_condition(int si, uint32_t actor) {
    Set *s = &sets[si];
    if (s->cond_form) return fme_call_script_vals(0, s->cond_form, actor, NULL, 0) != 0;
    if (s->cond_script) return fme_call_script_vals(s->cond_script, 0, actor, NULL, 0) != 0;
    return 1;
}
static int set_condition(int si, uint32_t actor) {
    Set *s = &sets[si];
    if (!s->cond_form && !s->cond_script) return 1;
    uint32_t h = ((uint32_t)si * 2654435761u ^ actor) % NCOND;
    CondCache *cc = NULL;
    for (int i = 0; i < 16; i++) {
        CondCache *c = &conds[(h + (uint32_t)i) % NCOND];
        if ((c->actor == actor && c->set == si) || !c->actor) {
            cc = c;
            break;
        }
    }
    if (!cc) cc = &conds[h];
    if (cc->actor != actor || cc->set != si) *cc = (CondCache){si, actor, -1, 0};
    if (is_main()) {
        cc->val = (int8_t)run_condition(si, actor);
        cc->want = 0;
        return cc->val;
    }
    cc->want = 1;
    return cc->val > 0;
}
// the file to play from a set for this group, or NULL
static const KFile *from_set(int si, uint32_t ad, uint32_t actor, int group, const char *vanilla_file, int fp, int kind) {
    Set *s = &sets[si];
    if (!s->enabled || s->fp != fp || !s->nf) return NULL;
    uint8_t mf = fme_weapon_mod_flags(actor);
    int cand[256], nc = 0, cond_hit = 0;
    for (int pass = 0; pass < 2 && !nc; pass++)   // conditional subfolders first, then the set's own files
        for (int i = 0; i < s->nf && nc < 256; i++) {
            const KFile *f = &s->f[i];
            if (f->off || f->kind != kind) continue;
            if (pass == 0 ? f->cond == C_NONE : f->cond != C_NONE) continue;
            int match;
            if (f->group < 0)
                match = vanilla_file && !strcasecmp(base_name(f->path), vanilla_file);
            else
                match = f->group == group || (s->match_base && (f->group & 0xff) == (group & 0xff));
            if (!match) continue;
            if (pass == 0 && !cond_ok(f->cond, actor, mf)) continue;
            if (pass == 0) cond_hit = 1;
            cand[nc++] = i;
        }
    (void)cond_hit;
    if (!nc) return NULL;
    if (!set_condition(si, actor)) return NULL;
    int pick;
    Pick *p = pick_slot(ad, si, kind ? group | kind << 24 : group);
    int pair;
    if (s->ordered) {
        pick = p->counter % nc;
        p->counter++;
    } else if (is_up_down((unsigned)group & 0xff, &pair)) {   // Up / Down: the same index as their aim or attack
        Pick *b = pick_slot(ad, si, (group & ~0xff) | pair);
        pick = b->last < nc ? b->last : rand() % nc;
    } else
        pick = rand() % nc;
    p->last = (uint16_t)pick;
    return &s->f[cand[pick]];
}
static int rank_cmp(const void *a, const void *b) {
    const Set *x = &sets[*(const int *)a], *y = &sets[*(const int *)b];
    if (x->cls != y->cls) return y->cls - x->cls;
    if (x->prio != y->prio) return y->prio - x->prio;
    return y->seq - x->seq;   // later registrations, later names and later entries first
}
// the override for this actor and group: forms (reference, weapon, base, race), their plugins, then everyone
typedef struct {
    char path[600];
    int set, poll;
} Choice;
// whether a set has a file of its own for the group (no conditions asked)
static int set_has_group(int si, int group) {
    const Set *s = &sets[si];
    for (int i = 0; i < s->nf; i++)
        if (!s->f[i].off && s->f[i].kind == K_NORMAL &&
            (s->f[i].group == group || (s->match_base && s->f[i].group >= 0 && (s->f[i].group & 0xff) == (group & 0xff))))
            return 1;
    return 0;
}
// kind K_START / K_STOP: a transition file, from the set that plays the group itself when that set has the group
static int choose_kind(uint32_t ad, int group, const char *vanilla_file, Choice *out, int kind) {
    uint32_t actor = AD_ACTOR(ad);
    if (!is_actor(actor) || !nentries) return 0;
    int fp = ad_is_1st(ad);
    uint32_t forms[4] = {FORM_ID(actor), 0, 0, 0};
    uint32_t w = weapon_of(actor), b = base_of(actor), r = race_of(actor);
    forms[1] = w ? FORM_ID(w) : 0;
    forms[2] = b ? FORM_ID(b) : 0;
    forms[3] = r ? FORM_ID(r) : 0;
    for (int level = 0; level < 3; level++) {
        for (int k = 0; k < (level == 2 ? 1 : 4); k++) {
            if (level < 2 && !forms[k]) continue;
            int list[512], n = 0;
            for (int i = 0; i < nentries && n < 512; i++) {
                const Entry *e = &entries[i];
                if ((level == 0 && e->kind == T_FORM && e->key == forms[k]) ||
                    (level == 1 && e->kind == T_MOD && e->key == forms[k] >> 24) || (level == 2 && e->kind == T_ALL))
                    list[n++] = e->set;
            }
            if (!n) continue;
            qsort(list, (size_t)n, sizeof *list, rank_cmp);
            for (int i = 0; i < n; i++) {
                const KFile *f = from_set(list[i], ad, actor, group, vanilla_file, fp, kind);
                if (!f && kind != K_NORMAL && set_has_group(list[i], group)) return 0;
                if (f) {
                    snprintf(out->path, sizeof out->path, "%s", f->path);
                    out->set = list[i];
                    out->poll = sets[list[i]].poll;
                    return 1;
                }
            }
        }
    }
    return 0;
}
static int choose(uint32_t ad, int group, const char *vanilla_file, Choice *out) {
    return choose_kind(ad, group, vanilla_file, out, K_NORMAL);
}

// ---- KF files on actors ----
typedef struct {
    char *path;
    uint32_t kf;
} KFCache;
static KFCache *kfs;
static int nkfs, capkfs;
static pthread_mutex_t kf_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t kf_seq(uint32_t kf) {   // KFModel: path +0, its sequence +4, its TESAnimGroup +8
    uint32_t s = kf ? rds32(kf + 4) : 0;
    return s >= 0x10000 && rds32(s) >= 0x00fd0000u && rds32(s) < 0x01200000u ? s : 0;
}
static uint32_t load_kf(const char *path) {
    pthread_mutex_lock(&kf_lock);
    for (int i = 0; i < nkfs; i++)
        if (!strcmp(kfs[i].path, path)) {
            uint32_t k = kfs[i].kf;
            pthread_mutex_unlock(&kf_lock);
            return k;
        }
    pthread_mutex_unlock(&kf_lock);
    uint32_t ml = rds32(FNV_MODEL_LOADER);
    if (!ml) return 0;
    uint32_t gpath = gstrdup(path), kf = fx->call_this(FNV_LOAD_KF, ml, 1, &gpath);
    gfree(gpath);
    if (kf && !kf_seq(kf)) kf = 0;   // no sequence in it
    // a reference of ours on the KF's sequence: LoadAnimation gives an actor the KF's own sequence when nothing else
    // refers to it (NiRefObject count +4 at 1), leaving no template for the next actor; with ours it always clones
    if (kf) wrs32(kf_seq(kf) + 4, rds32(kf_seq(kf) + 4) + 1);
    if (!kf) {
        static int w;
        if (w++ < 50) kerr("can't load %s", path);
    }
    pthread_mutex_lock(&kf_lock);
    if (nkfs == capkfs) {
        capkfs = capkfs ? capkfs * 2 : 64;
        kfs = realloc(kfs, sizeof *kfs * (size_t)capkfs);
    }
    kfs[nkfs++] = (KFCache){strdup(path), kf};
    pthread_mutex_unlock(&kf_lock);
    return kf;
}
static uint32_t mgr_find(uint32_t mgr, uint32_t name_ptr) {
    if (!mgr || !name_ptr) return 0;
    uint32_t slot = gmalloc(4);
    wrs32(slot, name_ptr);
    uint32_t s = fx->call_this(FNV_MGR_LOOKUP, mgr, 1, &slot);
    gfree(slot);
    return s;
}
// the group map's entry (key, its data) found by hand: NiTPointerMap {vtable, buckets count +4, buckets +8}, an entry
// {next, key, data}
static uint32_t map_entry(uint32_t map, uint32_t key) {
    uint32_t nb = map ? rds32(map + 4) : 0, b = map ? rds32(map + 8) : 0;
    if (!nb || !b) return 0;
    for (uint32_t e = rds32(b + 4u * (key % nb)); e; e = rds32(e))
        if (rds32(e + 4) == key) return e;
    return 0;
}
// the actor's own copy of a KF's sequence, attached to its animation data the first time
static uint32_t actor_sequence(uint32_t ad, const char *path) {
    uint32_t kf = load_kf(path);
    if (!kf || !ad) return 0;
    uint32_t kseq = kf_seq(kf);
    if (!kseq) return 0;
    uint32_t name = rds32(kseq + 8), mgr = AD_MGR(ad);
    static int tr = -1;
    if (tr < 0) tr = getenv("FME_TRACE_KNVSE") != NULL;
    if (tr) fx->log("kNVSE: attach %s: kf %08X seq %08X name %08X mgr %08X map %08X", path, kf, kseq, name, mgr, AD_MAP(ad));
    uint32_t s = mgr_find(mgr, name);
    if (s) return s;
    uint32_t map = AD_MAP(ad), key = KF_GROUP(kf), e = map_entry(map, key), old = e ? rds32(e + 8) : 0;
    uint32_t a[2] = {kf, 0};   // 0: now, not queued for later (Animation +0x104), as it does with 1 for most groups
    if (tr) fx->log("kNVSE:   group %04X entry %08X old %08X; loading", key, e, old);
    // a start or stop clip plays once (cycle type 2, Clamp), which LoadAnimation refuses for a movement or turn group
    // (base groups 3 to 0x10): it loads as a loop and gets its cycle type back
    const char *bn = base_name(path);
    uint32_t cyc = rds32(kseq + 0x24);
    int clamp = cyc == 2 && (key & 0xff) >= 3 && (key & 0xff) <= 0x10 && (strcasestr(bn, "_start") || strcasestr(bn, "_stop"));
    if (clamp) wrs32(kseq + 0x24, 0);
    // The game's own entry for the group stays as it is: LoadAnimation would add ours to it (a group with variants)
    // or replace it, freeing the sequence that plays (a group with one sequence: walks, runs, turns). So its key
    // is hidden while ours loads into an entry of its own, which is then kept under a key no group has.
    if (e) wrs32(e + 4, 0xffffu);
    fx->call_this(FNV_ANIM_LOAD, ad, 2, a);
    if (e) {
        uint32_t e2 = map_entry(map, key);
        if (e2 && e2 != e) wrs32(e2 + 4, 0xffffu);
        wrs32(e + 4, key);
        if (tr) {
            uint32_t v = e2 && e2 != e ? rds32(e2 + 8) : 0, ia[1] = {0xffffffffu};
            uint32_t sq = v ? fx->call_this(rds32(rds32(v) + 0x10), v, 1, ia) : 0;
            fx->log("kNVSE:   new entry %08X base %08X seq %08X name %s owner %08X", e2, v, sq, sq ? SEQ_NAME(sq) : "-", sq ? rds32(sq + 0x40) : 0);
        }
    }
    s = mgr_find(AD_MGR(ad), name);
    if (clamp) {
        wrs32(kseq + 0x24, cyc);
        if (s) wrs32(s + 0x24, cyc);
    }
    if (tr) fx->log("kNVSE:   attached: %08X", s);
    if (!s) {
        static int w;
        if (w++ < 50) kerr("%s didn't attach to %08X's animations", path, FORM_ID(AD_ACTOR(ad)));
    }
    return s;
}

// ---- text keys: Script:, scriptLine:, SoundPath: (fired as the sequence's time passes them) ----
typedef struct {
    float t;
    uint8_t type;   // 1 Script:, 2 scriptLine:, 3 SoundPath:
    char *arg;
    uint32_t script;
} TKey;
typedef struct {
    char *name;   // sequence name (KF path)
    TKey *k;
    int n;
    int has;
    int extra_n;   // added by AddAnimTextKey (kept here, the KF's own data isn't changed)
    float *extra_t;
    char **extra_s;
} KeyInfo;
static KeyInfo *keyinfo;
static int nkeyinfo, capkeyinfo;
static void key_add(KeyInfo *ki, float t, const char *text) {
    while (*text == ' ')
        text++;
    int type = 0;
    const char *arg = NULL;
    if (!strncasecmp(text, "Script:", 7))
        type = 1, arg = text + 7;
    else if (!strncasecmp(text, "scriptLine:", 11))
        type = 2, arg = text + 11;
    else if (!strncasecmp(text, "SoundPath:", 10))
        type = 3, arg = text + 10;
    if (!type) return;
    while (*arg == ' ')
        arg++;
    ki->k = realloc(ki->k, sizeof *ki->k * (size_t)(ki->n + 1));
    ki->k[ki->n++] = (TKey){t, (uint8_t)type, strdup(arg), 0};
    ki->has = 1;
}
// NiTextKeyExtraData: the keys {time, text} as {count +0xc, array +0x10}
static int seq_keys(uint32_t seq, float *t, const char **s, int max) {
    uint32_t tk = rds32(seq + 0x20);
    if (!tk) return 0;
    uint32_t n = rds32(tk + 0xc), arr = rds32(tk + 0x10);
    if (!arr || n > 4096) return 0;
    int k = 0;
    for (uint32_t i = 0; i < n && k < max; i++, k++) {
        t[k] = rdsf(arr + 8 * i);
        s[k] = gp(rds32(arr + 8 * i + 4));
        if (!s[k]) s[k] = "";
    }
    return k;
}
static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER;
static KeyInfo *keys_named(const char *name, int make) {
    for (int i = 0; i < nkeyinfo; i++)
        if (!strcasecmp(keyinfo[i].name, name)) return &keyinfo[i];
    if (!make) return NULL;
    if (nkeyinfo == capkeyinfo) {
        capkeyinfo = capkeyinfo ? capkeyinfo * 2 : 64;
        keyinfo = realloc(keyinfo, sizeof *keyinfo * (size_t)capkeyinfo);
    }
    KeyInfo *ki = &keyinfo[nkeyinfo++];
    memset(ki, 0, sizeof *ki);
    ki->name = strdup(name);
    ki->has = -1;
    return ki;
}
static KeyInfo *keys_of(uint32_t seq) {
    const char *name = SEQ_NAME(seq);
    if (!name) return NULL;
    KeyInfo *ki = keys_named(name, 1);
    if (ki->has < 0) {
        ki->has = 0;
        float t[512];
        const char *s[512];
        int n = seq_keys(seq, t, s, 512);
        for (int i = 0; i < n; i++)
            key_add(ki, t[i], s[i]);
        for (int i = 0; i < ki->extra_n; i++)
            key_add(ki, ki->extra_t[i], ki->extra_s[i]);
    }
    return ki;
}
typedef struct {
    uint32_t actor, ad, seq;
    float last;
    int idle_frames, custom;
} Track;
#define NTRACK 256
static Track tracks[NTRACK];
static int ntracks;
static void track(uint32_t ad, uint32_t seq, int custom) {
    if (!seq) return;
    pthread_mutex_lock(&key_lock);
    KeyInfo *ki = keys_of(seq);
    if ((ki && ki->has) || custom) {
        int i;
        for (i = 0; i < ntracks; i++)
            if (tracks[i].seq == seq && tracks[i].ad == ad) break;
        if (i == ntracks && ntracks < NTRACK) ntracks++;
        if (i < NTRACK) tracks[i] = (Track){AD_ACTOR(ad), ad, seq, -1.0f, 0, custom};
    }
    pthread_mutex_unlock(&key_lock);
}
static char this_anim[600];   // ThisAnim while a key's script or a custom group's script runs
static void play_sound(uint32_t actor, int fp, const char *rel) {
    char path[700];
    snprintf(path, sizeof path, "%s", rel);
    norm_path(path);
    size_t l = strlen(path);
    if (l < 4 || (strcasecmp(path + l - 4, ".wav") && strcasecmp(path + l - 4, ".ogg"))) {   // a folder: one of its sounds
        char dir[800], host[1300];
        snprintf(dir, sizeof dir, "Data\\Sound\\%s", path);
        if (!find_ci(dir, host, sizeof host)) return;
        DIR *d = opendir(host);
        if (!d) return;
        char *pick[256];
        int n = 0;
        struct dirent *e;
        while ((e = readdir(d)) && n < 256) {
            size_t k = strlen(e->d_name);
            if (k > 4 && (!strcasecmp(e->d_name + k - 4, ".wav") || !strcasecmp(e->d_name + k - 4, ".ogg")))
                pick[n++] = strdup(e->d_name);
        }
        closedir(d);
        if (!n) return;
        int i = rand() % n;
        char sub[900];
        snprintf(sub, sizeof sub, "%s\\%s", path, pick[i]);
        snprintf(path, sizeof path, "%s", sub);
        for (int k = 0; k < n; k++)
            free(pick[k]);
    }
    char full[800];
    snprintf(full, sizeof full, "Data\\Sound\\%s", path);
    uint32_t h = gcalloc(1, 12), gpath = gstrdup(full);
    uint32_t a[4] = {h, gpath, fp ? 0x101u : 0x102u, 0};
    fx->call_this(FNV_SOUND_BY_PATH, FNV_AUDIO, 4, a);
    if (rds32(h) && rds32(h) != 0xffffffffu) {
        if (!fp) {
            uint32_t rs = rds32(actor + 0x64), node = rs ? rds32(rs + 0x14) : 0;
            if (node) fx->call_this(FNV_SOUND_FOLLOW, h, 1, &node);
        }
        uint32_t one = 1;
        fx->call_this(FNV_SOUND_PLAY, h, 1, &one);
    }
    gfree(gpath);
    gfree(h);
}
static void fire_key(TKey *k, uint32_t actor, int fp, const char *anim) {
    snprintf(this_anim, sizeof this_anim, "%s", anim);
    if (k->type == 1) {
        uint32_t fme_edid_find(const char *);   // fme_script.c: an editor id's form id
        uint32_t id = fme_edid_find(k->arg), f = id ? fx->lookup_form(id) : 0;
        if (f && FORM_TYPE(f) == 0x11)
            fme_call_script_vals(0, id, actor, NULL, 0);
        else {
            static int w;
            if (w++ < 20) kerr("text key Script: %s in %s: no such script", k->arg, anim);
        }
    } else if (k->type == 2) {
        if (!k->script) {
            char where[700];
            snprintf(where, sizeof where, "a scriptLine: key in %s", anim);
            char src[1200];
            snprintf(src, sizeof src, "%s%%rSetFunctionValue 1", k->arg);   // several lines make a body
            k->script = compile_condition(src, where);
            if (!k->script) k->script = 1;
        }
        if (k->script > 1) fme_call_script_vals(k->script, 0, actor, NULL, 0);
    } else if (k->type == 3)
        play_sound(actor, fp, k->arg);
    this_anim[0] = 0;
}
// custom animation groups (RegisterCustomAnimGroup): a script run each frame while an animation from a folder holding
// "<group>__<name>.kf" plays, and another when it stops
typedef struct {
    char name[64];
    uint32_t script, cleanup;
} Custom;
static Custom customs[64];
static int ncustoms;
static int custom_for(const char *path) {
    const char *bn = base_name(path), *u = strstr(bn, "__");
    if (!u) return -1;
    char nm[64];
    snprintf(nm, sizeof nm, "%s", u + 2);
    char *dot = strrchr(nm, '.');
    if (dot) *dot = 0;
    for (int i = 0; i < ncustoms; i++)
        if (!strcasecmp(customs[i].name, nm)) return i;
    return -1;
}
static void run_custom(int ci, int cleanup, uint32_t actor, const char *anim, int fp) {
    uint32_t s = cleanup ? customs[ci].cleanup : customs[ci].script;
    if (!s) return;
    Val a[2];
    a[0].type = V_STR;
    a[0].s = (char *)anim;
    a[1].type = V_NUM;
    a[1].n = fp;
    snprintf(this_anim, sizeof this_anim, "%s", anim);
    fme_call_script_vals(0, s, actor, a, 2);
    this_anim[0] = 0;
}
static void keys_frame(void) {
    pthread_mutex_lock(&key_lock);
    Track now[NTRACK];
    int n = ntracks;
    memcpy(now, tracks, sizeof(Track) * (size_t)n);
    pthread_mutex_unlock(&key_lock);
    for (int i = 0; i < n; i++) {
        Track *t = &now[i];
        int state = (int)rds32(t->seq + 0x44);
        const char *name = SEQ_NAME(t->seq);
        if (!name || state == 0 || AD_MGR(t->ad) != rds32(t->seq + 0x40) || state == 3) {
            t->idle_frames++;
            if (t->custom && t->idle_frames == 1) {
                int ci = custom_for(name ? name : "");
                if (ci >= 0) run_custom(ci, 1, t->actor, name, ad_is_1st(t->ad));
            }
            continue;
        }
        t->idle_frames = 0;
        float cur = rdsf(t->seq + 0x3c), prev = t->last;
        int fp = ad_is_1st(t->ad);
        if (t->custom) {
            int ci = custom_for(name);
            if (ci >= 0) run_custom(ci, 0, t->actor, name, fp);
        }
        // a player's keys play from the view that is seen (kNVSE: the hidden view's only when the seen one has none)
        if (t->actor == player() && fp != player_in_1st()) {
            t->last = cur;
            continue;
        }
        pthread_mutex_lock(&key_lock);
        KeyInfo *ki = keys_named(name, 0);
        int nk = ki ? ki->n : 0;
        TKey *k = ki ? ki->k : NULL;
        pthread_mutex_unlock(&key_lock);
        float begin = rdsf(t->seq + 0x2c), end = rdsf(t->seq + 0x30);
        for (int j = 0; j < nk; j++) {
            float kt = k[j].t;
            int hit;
            if (prev < 0)
                hit = kt <= cur && kt >= begin && cur - kt < 0.1f;   // just started
            else if (cur >= prev)
                hit = kt > prev && kt <= cur;
            else   // looped round
                hit = (kt > prev && kt <= end) || (kt >= begin && kt <= cur);
            if (hit) fire_key(&k[j], t->actor, fp, name);
        }
        t->last = cur;
    }
    pthread_mutex_lock(&key_lock);   // write back times; drop what stopped long ago
    for (int i = 0; i < n && i < ntracks; i++)
        if (tracks[i].seq == now[i].seq && tracks[i].ad == now[i].ad) tracks[i] = now[i];
    int w = 0;
    for (int i = 0; i < ntracks; i++)
        if (tracks[i].idle_frames < 120) tracks[w++] = tracks[i];
    ntracks = w;
    pthread_mutex_unlock(&key_lock);
}

// ---- QueueNextAnim: a KF played the next time its exact group plays ----
typedef struct {
    uint32_t ad;
    int group;
    char path[600];
} Queued;
static Queued queued[64];
static int nqueued;

// ---- pollCondition: groups that play from a polled set ----
typedef struct {
    uint32_t ad;
    int group, set, seqtype;
    uint32_t seq;
} Polled;
static Polled polled[128];
static int npolled;

uint32_t fme_knvse_mt_start(uint32_t ad, uint32_t dest, unsigned group, int seqtype);
void fme_knvse_rek_start(uint32_t ad, uint32_t dest, unsigned group);
void fme_knvse_mt_start_after(uint32_t ad);
uint32_t fme_knvse_mt_root_state(uint32_t seq, uint32_t state);
// ---- the hook: AnimData::TransitionToSequence(sequence, group, sequence type), ecx the anim data ----
static int replaying;
// ---- kNVSE's script events that steer animations (handlers set with SetEventHandler, results with
// SetFunctionValue), run on the game's thread only:
// kNVSE:InterceptPlayAnimGroup (group ID, sequence path), on the actor, as a group starts (after kNVSE's own override
//   is chosen): a number plays that group's sequence instead (255: play the one chosen), a string loads and plays that
//   KF. The first handler with a result that works decides.
// kNVSE:InterceptStopSequence (sequence type), on the actor, as a sequence type is to stop (AnimData, 0x4994f0): a
//   non-zero number keeps it playing.
// kNVSE:OnActorUpdate, on the actor, before its animations update (0x8885c9); for an actor updated on a worker
//   thread, at the extension's next frame step on the game's thread.
int fme_plugin_event_result(const char *name, uint32_t this_obj, const Val *args, int nargs,
                            int (*take)(void *ctx, int kind, double num, const char *str), void *ctx);   // fme_expr.c
static uint32_t group_sequence(uint32_t ad, unsigned gid);
typedef struct {
    uint32_t ad, seq;
    int skip;
} PlayIntercept;
static int intercept_play_take(void *ctx, int kind, double num, const char *str) {
    PlayIntercept *pi = ctx;
    if (kind == 1) {
        unsigned g = (unsigned)(int)num;
        if ((g & 0xff) == 0xff) pi->skip = 1;
        else pi->seq = group_sequence(pi->ad, g);
        return 0;
    }
    if (str && *str && (pi->seq = actor_sequence(pi->ad, str))) return 0;
    return 1;
}
static uint32_t intercept_play(uint32_t ad, uint32_t dest, int group) {
    if (!dest || !is_main()) return 0;
    const char *nm = SEQ_NAME(dest);
    Val a[2] = {{.type = V_NUM, .n = group & 0xff}, {.type = V_STR, .s = (char *)(nm ? nm : "")}};
    PlayIntercept pi = {ad, 0, 0};
    fme_plugin_event_result("kNVSE:InterceptPlayAnimGroup", AD_ACTOR(ad), a, 2, intercept_play_take, &pi);
    return pi.skip || pi.seq == dest || !pi.seq || SEQ_GROUP(pi.seq) == 0xffff ? 0 : pi.seq;
}
static int intercept_stop_take(void *ctx, int kind, double num, const char *str) {
    (void)str;
    if (kind != 1) return 1;
    *(int *)ctx = num != 0;
    return 0;
}
// 1: the sequence type keeps playing
int fme_knvse_stop_intercept(uint32_t ad, uint32_t seqtype) {
    if (!fx || !ad || !is_main() || !is_actor(AD_ACTOR(ad))) return 0;
    Val a[1] = {{.type = V_NUM, .n = seqtype}};
    int keep = 0;
    fme_plugin_event_result("kNVSE:InterceptStopSequence", AD_ACTOR(ad), a, 1, intercept_stop_take, &keep);
    return keep;
}
// off the game's thread (the high process actors update on worker threads) the actor is noted, and its event is sent
// from the game's thread later in the frame (actor_updates_frame), once per actor
static uint32_t upd_pending[256];
static int nupd;
static pthread_mutex_t upd_lock = PTHREAD_MUTEX_INITIALIZER;
void fme_knvse_actor_update(uint32_t actor) {
    if (!fx || !actor) return;
    if (is_main()) {
        fme_plugin_event("kNVSE:OnActorUpdate", actor, NULL, 0);
        return;
    }
    pthread_mutex_lock(&upd_lock);
    int i;
    for (i = 0; i < nupd && upd_pending[i] != actor; i++)
        ;
    if (i == nupd && nupd < 256) upd_pending[nupd++] = actor;
    pthread_mutex_unlock(&upd_lock);
}
static void actor_updates_frame(void) {
    uint32_t list[256];
    pthread_mutex_lock(&upd_lock);
    int n = nupd;
    memcpy(list, upd_pending, sizeof(uint32_t) * (size_t)n);
    nupd = 0;
    pthread_mutex_unlock(&upd_lock);
    for (int i = 0; i < n; i++)
        if (is_actor(list[i])) fme_plugin_event("kNVSE:OnActorUpdate", list[i], NULL, 0);
}
void fme_knvse_transition(CPU *c, uint32_t ad) {
    if (!fx) fx = fme_api();
    if (!scanned) ensure_scanned();
    uint32_t dest = rds32(c->esp), sp = c->esp;
    int group = rds16(c->esp + 4), seqtype = (int)rds32(c->esp + 8);
    if (!ad || !is_actor(AD_ACTOR(ad))) return;
    uint32_t chosen = 0;
    int set = -1, poll = 0;
    for (int i = 0; i < nqueued; i++)   // QueueNextAnim
        if (queued[i].ad == ad && queued[i].group == group) {
            char p[600];
            snprintf(p, sizeof p, "%s", queued[i].path);
            queued[i] = queued[--nqueued];
            chosen = actor_sequence(ad, p);
            break;
        }
    if (!chosen && nentries) {
        const char *vf = dest && SEQ_NAME(dest) ? base_name(SEQ_NAME(dest)) : NULL;
        Choice ch;
        pthread_mutex_lock(&reg_lock);
        int found = choose(ad, group, vf, &ch);
        pthread_mutex_unlock(&reg_lock);
        if (found) {
            chosen = actor_sequence(ad, ch.path);
            set = ch.set;
            poll = ch.poll;
        }
    }
    c->esp = sp;
    static int trace = -1;
    if (trace < 0) trace = getenv("FME_TRACE_KNVSE") != NULL;
    if (trace) {
        static int n;
        static int cap = -1;
        if (cap < 0) cap = getenv("FME_TRACE_KNVSE_MAX") ? atoi(getenv("FME_TRACE_KNVSE_MAX")) : 400;
        if (n++ < cap)
            fx->log("kNVSE: %08X %s group %04X type %d: %s%s%s", FORM_ID(AD_ACTOR(ad)), ad_is_1st(ad) ? "1st" : "3rd",
                    group, seqtype, dest && SEQ_NAME(dest) ? SEQ_NAME(dest) : "(none)", chosen ? " -> " : "",
                    chosen && SEQ_NAME(chosen) ? SEQ_NAME(chosen) : "");
    }
    if (chosen) {
        wrs32(c->esp, chosen);
        dest = chosen;
    }
    uint32_t got = intercept_play(ad, dest, group);
    c->esp = sp;
    if (got) {
        if (trace) fx->log("kNVSE: InterceptPlayAnimGroup: %s -> %s", dest && SEQ_NAME(dest) ? SEQ_NAME(dest) : "(none)", SEQ_NAME(got));
        wrs32(c->esp, got);
        dest = got;
        group = (int)SEQ_GROUP(got);
        wrs16(c->esp + 4, (uint16_t)group);
        poll = 0;
    }
    fme_knvse_rek_start(ad, dest, (unsigned)group);
    uint32_t mt = fme_knvse_mt_start(ad, dest, (unsigned)group, seqtype);
    if (mt != dest) {
        wrs32(c->esp, mt);
        dest = mt;
    }
    if (!replaying) {   // what plays now in a polled group
        int i;
        for (i = 0; i < npolled; i++)
            if (polled[i].ad == ad && polled[i].seqtype == seqtype) break;
        if (poll && set >= 0) {
            if (i == npolled && npolled < 128) npolled++;
            if (i < 128) polled[i] = (Polled){ad, group, set, seqtype, dest};
        } else if (i < npolled)
            polled[i] = polled[--npolled];
    }
    if (dest) track(ad, dest, dest && custom_for(SEQ_NAME(dest) ? SEQ_NAME(dest) : "") >= 0);
}
static int looping_group(int g) {
    int b = g & 0xff;
    const char *n = group_names[b];
    return b == 0 || (b >= 3 && b <= 10) || !strncasecmp(n, "Turn", 4) || !strncasecmp(n, "Aim", 3) ||
           !strcasecmp(n, "BlockIdle") || strstr(n, "Loop") != NULL || !strcasecmp(n, "HandGrip1") ||
           !strncasecmp(n, "HandGrip", 8);
}
static void poll_frame(void) {
    for (int i = 0; i < npolled; i++) {
        Polled p = polled[i];
        if (!looping_group(p.group) || rds32(p.ad + 0xe0 + 4u * (uint32_t)p.seqtype) != p.seq) continue;
        Choice ch;
        const char *vf = NULL;
        pthread_mutex_lock(&reg_lock);
        int found = choose(p.ad, p.group, vf, &ch);
        pthread_mutex_unlock(&reg_lock);
        if (found && ch.set == p.set) continue;
        replaying = 1;
        uint32_t a[4] = {(uint32_t)p.group, 1, 0xffffffffu, (uint32_t)p.seqtype};
        fx->call_this(FNV_ANIM_PLAY_GROUP, p.ad, 4, a);   // the group again: it switches set (or falls back)
        replaying = 0;
        polled[i] = polled[--npolled];
        i--;
    }
    for (int i = 0; i < NCOND; i++)   // conditions the animation threads asked for
        if (conds[i].want && conds[i].actor) {
            conds[i].val = (int8_t)run_condition(conds[i].set, conds[i].actor);
            conds[i].want = 0;
        }
}

// ---- kNVSE's events: movement flags (ActorMover::GetMovementFlags, virtual 8) ----
static const struct {
    const char *on, *off;
    uint32_t bit;
} move_events[] = {
    {"kNVSE:OnSneak", "kNVSE:OnSneakEnd", 0x400},           {"kNVSE:OnWalk", "kNVSE:OnWalkEnd", 0x100},
    {"kNVSE:OnSwim", "kNVSE:OnSwimEnd", 0x800},             {"kNVSE:OnRun", "kNVSE:OnRunEnd", 0x200},
    {"kNVSE:OnJump", "kNVSE:OnJumpEnd", 0x1000},            {"kNVSE:OnFall", "kNVSE:OnFallEnd", 0x4000},
    {"kNVSE:OnFly", "kNVSE:OnFlyEnd", 0x2000},              {"kNVSE:OnSlide", "kNVSE:OnSlideEnd", 0x8000},
    {"kNVSE:OnMoveForward", "kNVSE:OnMoveForwardEnd", 1},   {"kNVSE:OnMoveBackward", "kNVSE:OnMoveBackwardEnd", 2},
    {"kNVSE:OnMoveLeft", "kNVSE:OnMoveLeftEnd", 4},         {"kNVSE:OnMoveRight", "kNVSE:OnMoveRightEnd", 8},
    {"kNVSE:OnTurnLeft", "kNVSE:OnTurnLeftEnd", 0x10},      {"kNVSE:OnTurnRight", "kNVSE:OnTurnRightEnd", 0x20},
};
typedef struct {
    uint32_t actor, flags;
} MoveState;
static MoveState moves[512];
static int nmoves;
static void move_one(uint32_t actor) {
    uint32_t mover = rds32(actor + 0x190);
    if (!mover) return;
    uint32_t f = fx->call_this(rds32(rds32(mover) + 4u * 8u), mover, 0, NULL) & 0xffff;
    int i;
    for (i = 0; i < nmoves; i++)
        if (moves[i].actor == actor) break;
    if (i == nmoves) {
        if (nmoves == 512) return;
        moves[nmoves++] = (MoveState){actor, f};
        return;
    }
    uint32_t was = moves[i].flags;
    moves[i].flags = f;
    if (was == f) return;
    Val a[2] = {{.type = V_NUM, .n = was}, {.type = V_NUM, .n = f}};
    fme_plugin_event("kNVSE:OnMoveFlagsChange", actor, a, 2);
    for (size_t k = 0; k < sizeof move_events / sizeof move_events[0]; k++) {
        uint32_t b = move_events[k].bit;
        if ((f & b) && !(was & b)) fme_plugin_event(move_events[k].on, actor, NULL, 0);
        if (!(f & b) && (was & b)) fme_plugin_event(move_events[k].off, actor, NULL, 0);
    }
}
static void moves_frame(void) {
    uint32_t p = player();
    if (p) move_one(p);
    // the actors in high process (ProcessLists: objects at +4, the high range from beginOffsets[0] +0x18 to endOffsets[0] +0x28)
    uint32_t pl = 0x011e0e80u, arr = rds32(pl + 8), from = rds32(pl + 0x18), to = rds32(pl + 0x28);
    if (arr && to > from && to - from < 2000)
        for (uint32_t i = from; i < to; i++) {
            uint32_t a = rds32(arr + 4 * i);
            if (a && a != p && is_actor(a)) move_one(a);
        }
}

// ---- settings (kNVSE.ini's names and defaults; kept for the session, as SetkNVSESetting does) ----
typedef struct {
    const char *name;
    double v, lo, hi;
    int is_bool;
} Setting;
static Setting settings[] = {
    {"bBlendSmoothing", 1, 0, 1, 1},
    {"fBlendSmoothness", 0, 0, 1, 0},
    {"bFixSpineBlendBug", 1, 0, 1, 1},
    {"bFixWeaponHandBlend", 1, 0, 1, 1},
    {"bKeepLeftHandOnWeapon", 1, 0, 1, 1},
    {"bFixBlendFromPose", 1, 0, 1, 1},
    {"bFixWeaponParentSwitch", 1, 0, 1, 1},
    {"bEaseWeaponHolster", 1, 0, 1, 1},
    {"bFixGaitSwitch", 1, 0, 1, 1},
    {"bFixMovementMorphKeys", 1, 0, 1, 1},
    {"bFixOverlappingBlends", 1, 0, 1, 1},
    {"bFixBlendSamePriority", 1, 0, 1, 1},
    {"bFixBlendAnimMultipliers", 1, 0, 1, 1},
    {"bFixAttackISTransition", 1, 0, 1, 1},
    {"bMovementTransitions", 1, 0, 1, 1},
    {"bAimTransitions", 1, 0, 1, 1},
    {"bFixEndKeyTimeShorterThanStopTime", 1, 0, 1, 1},
    {"bFixWrongAKeyInRespectEndKeyAnim", 1, 0, 1, 1},
    {"bFixWrongPrnKey", 1, 0, 1, 1},
    {"bFixWrongAnimName", 1, 0, 1, 1},
    {"bFixMissingPrnKey", 1, 0, 1, 1},
    {"bFixShortGaitBlend", 1, 0, 1, 1},
    {"bFixWeaponStance", 1, 0, 1, 1},
    {"bFixReloadStartAllowReloadTweak", 1, 0, 1, 1},
    {"bFixLoopingReloads", 1, 0, 1, 1},
    {"bFixModReloadAnims", 1, 0, 1, 1},
    {"bFixNPCLoopingReloads", 1, 0, 1, 1},
    {"bFixAccumRootBlend", 1, 0, 1, 1},
    {"bFixRootMotionAfterMovement", 1, 0, 1, 1},
    {"bFixAimUpDownVariants", 1, 0, 1, 1},
    {"bFixIdleStrafing", 1, 0, 1, 1},
    {"bJamAfterShot", 0, 0, 1, 1},
    {"iConsoleLogLevel", 1, 0, 2, 0},
    {"iErrorLogLevel", 1, 0, 2, 0},
    {"bWeaponHandBlendDebugLog", 0, 0, 1, 1},
};
static char legacy_paths[512] = "B42Inject,B42Interact,B42Loot";
static Setting *setting_named(const char *n) {
    for (size_t i = 0; i < sizeof settings / sizeof settings[0]; i++) {
        const char *full = settings[i].name, *shortn = full + 1;
        if (!strcasecmp(n, full) || !strcasecmp(n, shortn)) return &settings[i];
        if (!strncasecmp(shortn, "Fix", 3) && !strcasecmp(n, shortn + 3)) return &settings[i];
    }
    return NULL;
}

// ---- logging, as kNVSE.ini's [General] iConsoleLogLevel (what kNVSE did) and iErrorLogLevel (what went wrong) say:
// 0 nothing, 1 kNVSE.log in the game's folder, 2 kNVSE.log and the console. Both change at once (SetkNVSESetting).
// The port's own log (FME) gets every line whatever the levels, as it does the other plugins'.
static pthread_mutex_t klog_lock = PTHREAD_MUTEX_INITIALIZER;
static void klog_line(const char *level_name, const char *fmt, va_list ap) {
    char b[1200];
    vsnprintf(b, sizeof b, fmt, ap);
    if (!fx) fx = fme_api();
    fx->log("kNVSE: %s", b);
    Setting *lv = setting_named(level_name);
    int level = lv ? (int)lv->v : 1;
    if (level <= 0) return;
    static FILE *f;
    static int opened;
    pthread_mutex_lock(&klog_lock);
    if (!opened) {   // new each session, as the DLL's was
        opened = 1;
        char path[1200];
        snprintf(path, sizeof path, "%s/kNVSE.log", rt_game_dir);
        f = fopen(path, "w");
    }
    if (f) {
        fprintf(f, "%s\n", b);
        fflush(f);
    }
    pthread_mutex_unlock(&klog_lock);
    if (level >= 2) fx->console_print("kNVSE: %s", b);
}
static void klog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    klog_line("iConsoleLogLevel", fmt, ap);
    va_end(ap);
}
static void kerr(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    klog_line("iErrorLogLevel", fmt, ap);
    va_end(ap);
}
static void settings_load(void) {   // Data\NVSE\Plugins\kNVSE.ini, when the player has one
    char host[1200];
    if (!find_ci("Data/NVSE/Plugins/kNVSE.ini", host, sizeof host)) return;
    FILE *f = fopen(host, "r");
    if (!f) return;
    char line[600];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == ';' || line[0] == '[') continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        while (*k == ' ')
            k++;
        for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]);)
            *--e = 0;
        v[strcspn(v, "\r\n;")] = 0;
        if (!strcasecmp(k, "sLegacyAnimTimePaths")) {
            snprintf(legacy_paths, sizeof legacy_paths, "%s", v);
            continue;
        }
        Setting *s = setting_named(k);
        if (s) s->v = atof(v);
    }
    fclose(f);
}

// ---- commands ----
#define ARGS(n)                                                                                                        \
    FMEArg a[n];                                                                                                       \
    memset(a, 0, sizeof a);                                                                                            \
    *r = 0;                                                                                                            \
    if (!fx->extract_args(c, a, n)) return 1
#define HAS(i) (a[i].type != FME_PARAM_ABSENT)
static uint8_t mod_of(const FMECall *c) {
    return c->script ? (uint8_t)(FORM_ID(c->script) >> 24) : 0xff;
}
static int opt_int(const FMEArg *a, int def) {
    return a->type == FME_PARAM_ABSENT ? def : (int)a->u;
}
static float opt_float(const FMEArg *a, float def) {
    return a->type == FME_PARAM_ABSENT ? def : a->f;
}
static void arg_path(const FMEArg *a, char *out, size_t n) {
    snprintf(out, n, "%s", a->s);
    norm_path(out);
    if (starts_ci(out, "data\\meshes\\"))
        memmove(out, out + 12, strlen(out + 12) + 1);
    else if (starts_ci(out, "meshes\\"))
        memmove(out, out + 7, strlen(out + 7) + 1);
}
static void ret_str(const FMECall *c, double *r, const char *s) {
    *r = fme_str_new(s, mod_of(c));
}
static int is_kf(const char *p) {
    size_t l = strlen(p);
    return l > 3 && !strcasecmp(p + l - 3, ".kf");
}
// a sequence playing or loaded on the actor, by path
static uint32_t seq_on(uint32_t ad, const char *path) {
    uint32_t mgr = ad ? AD_MGR(ad) : 0;
    if (!mgr) return 0;
    uint32_t arr = rds32(mgr + 0x38);
    uint16_t n = rds16(mgr + 0x3e);
    for (uint32_t i = 0; arr && i < n; i++) {
        uint32_t s = rds32(arr + 4 * i);
        const char *nm = s ? SEQ_NAME(s) : NULL;
        if (nm && !strcasecmp(nm, path)) return s;
    }
    return 0;
}
// the sequence on the player in the view asked for, or the other view (kNVSE: current view first)
static uint32_t find_seq(uint32_t actor, const char *path, int fp, uint32_t *ad_out) {
    uint32_t ad = anim_data(actor, fp), s = seq_on(ad, path);
    if (!s && actor == player() && fp < 0) {
        ad = anim_data(actor, !player_in_1st());
        s = seq_on(ad, path);
    }
    if (ad_out) *ad_out = ad;
    return s;
}
// registering overrides from scripts: a single KF or a folder's KF files (directly in it) make one set
static int script_set(const char *path, int fp, int enable, int poll, uint32_t cond, int match_base, uint32_t script) {
    char rel[600];
    snprintf(rel, sizeof rel, "%s", path);
    norm_path(rel);
    if (starts_ci(rel, "data\\meshes\\")) memmove(rel, rel + 12, strlen(rel + 12) + 1);
    if (starts_ci(rel, "meshes\\")) memmove(rel, rel + 7, strlen(rel + 7) + 1);
    size_t l = strlen(rel);
    while (l && rel[l - 1] == '\\')
        rel[--l] = 0;
    for (int i = 0; i < nsets; i++)   // the same path again: enabled or not, its condition replaced
        if (sets[i].cls == 3 && sets[i].fp == fp && !strcmp(sets[i].src, rel)) {
            sets[i].enabled = enable;
            if (enable) {
                sets[i].poll = poll;
                sets[i].cond_form = cond;
                sets[i].match_base = match_base;
                sets[i].seq = ++seq_counter;
            }
            return i;
        }
    if (!enable) {   // the set holding these files is turned off
        for (int i = 0; i < nsets; i++)
            for (int k = 0; k < sets[i].nf; k++)
                if (!strcmp(sets[i].f[k].path, rel) || starts_ci(sets[i].f[k].path, rel)) sets[i].enabled = 0;
        return -1;
    }
    int si = new_set(rel, fp, 3);
    Set *s = &sets[si];
    s->poll = poll;
    s->cond_form = cond;
    s->match_base = match_base;
    char host[1300], dr[700];
    snprintf(dr, sizeof dr, "Data\\Meshes\\%s", rel);
    if (is_kf(rel))
        set_add_file(s, rel, C_NONE);
    else if (find_ci(dr, host, sizeof host)) {
        DIR *d = opendir(host);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            char r2[900];
            snprintf(r2, sizeof r2, "%s\\%s", rel, e->d_name);
            if (is_kf(e->d_name)) set_add_file(s, r2, C_NONE);
        }
        if (d) closedir(d);
    }
    if (!s->nf) {
        nsets--;
        kerr("%s: no KF files (%s %08X)", path, script ? "script" : "plugin", script);
        return -1;
    }
    qsort(s->f, (size_t)s->nf, sizeof *s->f, file_cmp);
    klog("%s %08X registered %s (%d files, %s person)", script ? "script" : "plugin", script, rel, s->nf, fp ? "first" : "third");
    return si;
}
static int c_setweaponanimationpath(const FMECall *c, double *r) {
    ARGS(4);
    if (!a[0].u) return 1;
    ensure_scanned();
    pthread_mutex_lock(&reg_lock);
    int si = script_set(a[3].s, a[1].u != 0, a[2].u != 0, 0, 0, 0, c->script ? FORM_ID(c->script) : 0);
    if (si >= 0) target_form(FORM_ID(a[0].u), &si, 1, 0);
    pthread_mutex_unlock(&reg_lock);
    *r = si >= 0 || !a[2].u;
    return 1;
}
static int c_setactoranimationpath(const FMECall *c, double *r) {
    ARGS(6);
    ensure_scanned();
    int fp = a[0].u != 0;
    uint32_t cond = HAS(4) && a[4].u ? FORM_ID(a[4].u) : 0;
    pthread_mutex_lock(&reg_lock);
    int si = script_set(a[2].s, fp, a[1].u != 0, opt_int(&a[3], 0), cond, opt_int(&a[5], 0),
                        c->script ? FORM_ID(c->script) : 0);
    if (si >= 0) {
        if (c->this_obj)
            target_form(FORM_ID(c->this_obj), &si, 1, 0);
        else if (fp)
            target_form(0x14, &si, 1, 0);   // first person: the player's
        else
            add_entry(T_ALL, 0, si);
    }
    pthread_mutex_unlock(&reg_lock);
    *r = si >= 0 || !a[1].u;
    return 1;
}
static int c_setformanimationpath(const FMECall *c, double *r) {
    ARGS(7);
    if (!a[0].u) return 1;
    ensure_scanned();
    uint32_t cond = HAS(5) && a[5].u ? FORM_ID(a[5].u) : 0;
    pthread_mutex_lock(&reg_lock);
    int si = script_set(a[3].s, a[1].u != 0, a[2].u != 0, opt_int(&a[4], 0), cond, opt_int(&a[6], 0),
                        c->script ? FORM_ID(c->script) : 0);
    if (si >= 0) target_form(FORM_ID(a[0].u), &si, 1, 0);
    pthread_mutex_unlock(&reg_lock);
    *r = si >= 0 || !a[2].u;
    return 1;
}
static int c_copyanimationstoform(const FMECall *c, double *r) {
    ARGS(2);
    (void)c;
    *r = fme_knvse_copy_animations_to_form(a[0].u, a[1].u);
    return 1;
}
// ---- exports for other plugins: kNVSE.dll exports PluginOverrideFormAnimation, CopyAnimationsToForm and
// ClearFormAnimations (GetProcAddress) for NVSE plugins to call. The plugins reimplemented here call these instead
// (fme_knvse.h), with the same arguments: guest TESForm / Script pointers.
void fme_knvse_override_form_animation(uint32_t form, const char *path, int first_person, int enable, uint32_t condition_script,
                                       int poll_condition) {
    if (!form || !path || !*path) return;
    if (!fx) fx = fme_api();
    ensure_scanned();
    pthread_mutex_lock(&reg_lock);
    int si = script_set(path, first_person != 0, enable != 0, poll_condition != 0, condition_script ? FORM_ID(condition_script) : 0,
                        0, 0);
    if (si >= 0) target_form(FORM_ID(form), &si, 1, 0);
    pthread_mutex_unlock(&reg_lock);
}
int fme_knvse_copy_animations_to_form(uint32_t from_form, uint32_t to_form) {
    if (!from_form || !to_form) return 0;
    if (!fx) fx = fme_api();
    ensure_scanned();
    uint32_t from = FORM_ID(from_form), to = FORM_ID(to_form);
    pthread_mutex_lock(&reg_lock);
    int n = nentries, copied = 0;
    for (int i = 0; i < n; i++)
        if (entries[i].kind == T_FORM && entries[i].key == from) {
            add_entry(T_FORM, to, entries[i].set);
            copied++;
        }
    pthread_mutex_unlock(&reg_lock);
    return copied > 0;
}
int fme_knvse_clear_form_animations(uint32_t form) {   // every override on the form, from folders, JSON or scripts
    if (!form) return 0;
    if (!fx) fx = fme_api();
    ensure_scanned();
    uint32_t id = FORM_ID(form);
    pthread_mutex_lock(&reg_lock);
    int w = 0, cleared = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].kind == T_FORM && entries[i].key == id)
            cleared++;
        else
            entries[w++] = entries[i];
    nentries = w;
    pthread_mutex_unlock(&reg_lock);
    return cleared > 0;
}

// kNVSEReset: the folders and JSON files read again; what scripts registered stays
static int c_knvsereset(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    pthread_mutex_lock(&reg_lock);
    int w = 0;
    int *remap = calloc((size_t)nsets + 1, sizeof(int));
    for (int i = 0; i < nsets; i++) {
        if (sets[i].cls == 3) {
            remap[i] = w;
            sets[w++] = sets[i];
        } else {
            for (int k = 0; k < sets[i].nf; k++)
                free(sets[i].f[k].path);
            free(sets[i].f);
            free(sets[i].cond_text);
            remap[i] = -1;
        }
    }
    nsets = w;
    int we = 0;
    for (int i = 0; i < nentries; i++)
        if (remap[entries[i].set] >= 0) {
            entries[we] = entries[i];
            entries[we++].set = remap[entries[i].set];
        }
    nentries = we;
    free(remap);
    for (int i = 0; i < ndisabled_src; i++)
        free(disabled_src[i]);
    for (int i = 0; i < ndisabled_files; i++)
        free(disabled_files[i]);
    ndisabled_src = ndisabled_files = 0;
    memset(picks, 0, sizeof picks);
    memset(conds, 0, sizeof conds);
    scanned = 1;
    scan();
    pthread_mutex_unlock(&reg_lock);
    pthread_mutex_lock(&key_lock);
    for (int i = 0; i < nkeyinfo; i++)
        keyinfo[i].has = -1, keyinfo[i].n = 0;
    pthread_mutex_unlock(&key_lock);
    fx->console_print("kNVSE: overrides reloaded (%d sets)", nsets);
    if (c->script && !fx->is_console()) klog("kNVSEReset was called from a script (%08X)", FORM_ID(c->script));
    return 1;
}
// playing a KF on an actor: attached if needed, then activated (from the start)
static int play_path(uint32_t actor, const char *path, int fp, int prio, int start_over, float weight, float ease,
                     uint32_t sync) {
    uint32_t ad = anim_data(actor, fp);
    if (!ad) return 0;
    uint32_t s = actor_sequence(ad, path);
    if (!s) return 0;
    uint32_t mgr = AD_MGR(ad);
    if (rds32(s + 0x44)) {   // playing: deactivated first, to start over
        uint32_t d[2] = {s, fbits(0)};
        fx->call_this(FNV_MGR_DEACTIVATE, mgr, 2, d);
    }
    uint32_t q[6] = {s, (uint32_t)prio, (uint32_t)start_over, fbits(weight < 0 ? rdsf(s + 0x1c) : weight), fbits(ease),
                     sync};
    int ok = fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff;
    if (ok) track(ad, s, 0);
    return ok;
}
static int c_playanimationpath(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    if (!is_actor(c->this_obj)) return 1;
    *r = play_path(c->this_obj, p, opt_int(&a[1], -1), 0, 1, -1, 0, 0);
    return 1;
}
static int c_activateanim(const FMECall *c, double *r) {
    ARGS(7);
    char p[600], sp[600];
    arg_path(&a[0], p, sizeof p);
    if (!is_actor(c->this_obj)) return 1;
    uint32_t sync = 0;
    if (HAS(6) && a[6].s[0]) {
        arg_path(&a[6], sp, sizeof sp);
        sync = find_seq(c->this_obj, sp, opt_int(&a[1], -1), NULL);
        if (!sync) return 1;
    }
    *r = play_path(c->this_obj, p, opt_int(&a[1], -1), opt_int(&a[2], 0), opt_int(&a[3], 1), opt_float(&a[4], -1),
                   opt_float(&a[5], 0), sync);
    return 1;
}
static int c_deactivateanim(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad, s = find_seq(c->this_obj, p, -1, &ad);
    if (!s || !rds32(s + 0x44)) return 1;
    uint32_t q[2] = {s, fbits(opt_float(&a[1], 0))};
    *r = fx->call_this(FNV_MGR_DEACTIVATE, AD_MGR(ad), 2, q) & 0xff;
    return 1;
}
static int c_crossfadeanims(const FMECall *c, double *r) {
    ARGS(8);
    char src[600], dst[600];
    arg_path(&a[0], src, sizeof src);
    arg_path(&a[1], dst, sizeof dst);
    int fp = opt_int(&a[2], -1);
    uint32_t ad, s = find_seq(c->this_obj, src, fp, &ad);
    if (!s || !rds32(s + 0x44)) return 1;
    uint32_t d = actor_sequence(ad, dst), sync = 0;
    if (!d) return 1;
    if (HAS(7) && a[7].s[0]) {
        char sp[600];
        arg_path(&a[7], sp, sizeof sp);
        sync = seq_on(ad, sp);
        if (!sync) return 1;
    }
    uint32_t q[7] = {s,
                     d,
                     fbits(opt_float(&a[3], 0.2f)),
                     (uint32_t)opt_int(&a[4], 0),
                     (uint32_t)opt_int(&a[5], 1),
                     fbits(opt_float(&a[6], rdsf(d + 0x1c))),
                     sync};
    *r = fx->call_this(FNV_MGR_CROSSFADE, AD_MGR(ad), 7, q) & 0xff;
    return 1;
}
static int c_blendtoanim(const FMECall *c, double *r) {
    ARGS(9);
    char src[600], dst[600];
    arg_path(&a[0], src, sizeof src);
    arg_path(&a[1], dst, sizeof dst);
    uint32_t ad, s = find_seq(c->this_obj, src, opt_int(&a[2], -1), &ad);
    if (!s) return 1;
    uint32_t d = actor_sequence(ad, dst), sync = 0;
    if (!d) return 1;
    if (HAS(8) && a[8].s[0]) {
        char sp[600];
        arg_path(&a[8], sp, sizeof sp);
        sync = seq_on(ad, sp);
    }
    uint32_t q[7] = {d,
                     fbits(opt_float(&a[3], 0.2f)),
                     fbits(opt_float(&a[4], 0)),
                     (uint32_t)opt_int(&a[7], 0),
                     fbits(opt_float(&a[5], rdsf(s + 0x1c))),
                     fbits(opt_float(&a[6], rdsf(d + 0x1c))),
                     sync};
    *r = fx->call_this(FNV_SEQ_START_BLEND, s, 7, q) & 0xff;
    if (*r) track(ad, d, 0);
    return 1;
}
static int c_blendtoanimfrompose(const FMECall *c, double *r) {
    ARGS(6);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[1], -1)), s = ad ? actor_sequence(ad, p) : 0, sync = 0;
    if (!s) return 1;
    if (HAS(5) && a[5].s[0]) {
        char sp[600];
        arg_path(&a[5], sp, sizeof sp);
        sync = seq_on(ad, sp);
    }
    uint32_t q[5] = {s, fbits(opt_float(&a[3], 0)), fbits(opt_float(&a[2], 0.2f)), (uint32_t)opt_int(&a[4], 0), sync};
    *r = fx->call_this(FNV_MGR_BLEND_FROM_POSE, AD_MGR(ad), 5, q) & 0xff;
    if (*r) track(ad, s, 0);
    return 1;
}
static int c_loadanimation(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = anim_data(c->this_obj, (int)a[1].u);
    *r = ad && actor_sequence(ad, p) != 0;
    return 1;
}
static int c_isanimsequenceplaying(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    int st = s ? (int)rds32(s + 0x44) : 0;
    *r = st != 0 && st != 3;
    return 1;
}
static int c_getanimcurrenttime(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    *r = s ? rdsf(s + 0x3c) : 0;
    return 1;
}
static int c_setanimcurrenttime(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    if (!s) return 1;
    float freq = rdsf(s + 0x28), cur = rdsf(s + 0x3c);
    if (freq == 0) freq = 1;
    wrsf(s + 0x48, rdsf(s + 0x48) + (a[1].f - cur) / freq);   // the time offset moved so the sequence is at that time
    *r = 1;
    return 1;
}
static int c_setanimweight(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    if (s) wrsf(s + 0x1c, a[1].f), *r = 1;
    return 1;
}
static int c_getanimweight(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    *r = s ? rdsf(s + 0x1c) : 0;
    return 1;
}
static int c_setanimcycletype(const FMECall *c, double *r) {
    ARGS(3);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[2], -1)), s = ad ? actor_sequence(ad, p) : 0;
    if (s && a[1].u <= 2) wrs32(s + 0x24, a[1].u), *r = 1;
    return 1;
}
static int c_setanimdestframe(const FMECall *c, double *r) {
    ARGS(3);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = anim_data(c->this_obj, HAS(2) ? a[2].u != 0 : -1), s = ad ? actor_sequence(ad, p) : 0;
    if (s) wrsf(s + 0x54, a[1].f), *r = 1;
    return 1;
}
static int c_setglobalanimtime(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[1], -1));
    if (ad) wrsf(ad + 0xd0, a[0].f), *r = 1;
    return 1;
}
static int c_getglobalanimtime(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[0], -1));
    *r = ad ? rdsf(ad + 0xd0) : 0;
    return 1;
}
static int c_getanimmovementspeedmult(const FMECall *c, double *r) {
    *r = 0;
    uint32_t ad = anim_data(c->this_obj, -1);
    if (ad) *r = rdsf(ad + 0x10c);
    return 1;
}
static int c_isanimplayingalt(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ad = anim_data(c->this_obj, -1);
    for (int i = 0; ad && i < 8; i++) {
        uint32_t s = rds32(ad + 0xe0 + 4u * (uint32_t)i);
        if (s && (SEQ_GROUP(s) & 0xff) == (a[0].u & 0xff) && rds32(s + 0x44)) *r = 1;
    }
    return 1;
}
static int c_getactiveanims(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[0], -1)), mgr = ad ? AD_MGR(ad) : 0;
    uint32_t id = fme_arr_new(ARR_ARRAY, mod_of(c));
    uint32_t arr = mgr ? rds32(mgr + 0x38) : 0;
    uint16_t n = mgr ? rds16(mgr + 0x3e) : 0;
    for (uint32_t i = 0; arr && i < n; i++) {
        uint32_t s = rds32(arr + 4 * i);
        if (!s || !rds32(s + 0x44) || !SEQ_NAME(s)) continue;
        Val v = {.type = V_STR, .s = (char *)SEQ_NAME(s)};
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
static int c_getplayinganimsequencepaths(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[0], -1));
    uint32_t id = fme_arr_new(ARR_ARRAY, mod_of(c));
    for (int i = 0; i < 8; i++) {
        uint32_t s = ad ? rds32(ad + 0xe0 + 4u * (uint32_t)i) : 0;
        Val v = {.type = V_STR, .s = (char *)(s && SEQ_NAME(s) ? SEQ_NAME(s) : "")};
        fme_arr_push(id, &v);
    }
    *r = id;
    return 1;
}
static void put_num(uint32_t id, const char *k, double n) {
    Val key = {.type = V_STR, .s = (char *)k}, v = {.type = V_NUM, .n = n};
    fme_arr_set(id, &key, &v);
}
static void put_str(uint32_t id, const char *k, const char *s) {
    Val key = {.type = V_STR, .s = (char *)k}, v = {.type = V_STR, .s = (char *)s};
    fme_arr_set(id, &key, &v);
}
static uint32_t attributes(uint32_t s, uint32_t ad, unsigned gid, uint8_t mod) {
    uint32_t id = fme_arr_new(ARR_STRINGMAP, mod);
    put_str(id, "sequenceName", SEQ_NAME(s) ? SEQ_NAME(s) : "");
    put_num(id, "seqWeight", rdsf(s + 0x1c));
    put_num(id, "cycleType", rds32(s + 0x24));
    put_num(id, "frequency", rdsf(s + 0x28));
    put_num(id, "beginKeyTime", rdsf(s + 0x2c));
    put_num(id, "endKeyTime", rdsf(s + 0x30));
    if (ad) {
        put_num(id, "lastTime", rdsf(s + 0x34));
        put_num(id, "weightedLastTime", rdsf(s + 0x38));
        put_num(id, "lastScaledTime", rdsf(s + 0x3c));
        put_num(id, "state", rds32(s + 0x44));
        put_num(id, "offset", rdsf(s + 0x48));
        put_num(id, "startTime", rdsf(s + 0x4c));
        put_num(id, "endTime", rdsf(s + 0x50));
        put_num(id, "calculatedTime", rdsf(s + 0x3c));
    }
    const char *acc = gp(rds32(s + 0x5c));
    put_str(id, "accumRootName", acc ? acc : "");
    if (gid != 0xffff) {
        unsigned b = gid & 0xff;
        put_num(id, "animGroupId", gid);
        if (b < NGROUPS) {
            groups_init();
            put_num(id, "sequenceType", rds32(FNV_GROUP_INFO + GI_SIZE * b + 8));
            put_num(id, "keyType", rds32(FNV_GROUP_INFO + GI_SIZE * b + 0xc));
            put_str(id, "animGroupName", group_names[b]);
        }
        if (ad) put_num(id, "multiplier", 1.0);
    }
    float t[512];
    const char *ks[512];
    int n = seq_keys(s, t, ks, 512);
    if (n) {
        uint32_t times = fme_arr_new(ARR_ARRAY, mod), vals = fme_arr_new(ARR_ARRAY, mod);
        for (int i = 0; i < n; i++) {
            Val tv = {.type = V_NUM, .n = t[i]}, sv = {.type = V_STR, .s = (char *)ks[i]};
            fme_arr_push(times, &tv);
            fme_arr_push(vals, &sv);
        }
        Val k1 = {.type = V_STR, .s = "textKeyTimes"}, v1 = {.type = V_ARR, .arr = times};
        Val k2 = {.type = V_STR, .s = "textKeyValues"}, v2 = {.type = V_ARR, .arr = vals};
        fme_arr_set(id, &k1, &v1);
        fme_arr_set(id, &k2, &v2);
    }
    return id;
}
static int c_getanimationattributes(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = 0, s = 0;
    unsigned gid = 0xffff;
    if (is_actor(c->this_obj)) s = find_seq(c->this_obj, p, -1, &ad);
    if (s) gid = SEQ_GROUP(s);
    else {   // not on an actor: the file's own sequence, whose group the KFModel keeps
        uint32_t kf = load_kf(p);
        s = kf ? kf_seq(kf) : 0;
        if (s) gid = KF_GROUP(kf);
        ad = 0;
    }
    if (s) *r = attributes(s, ad, gid, mod_of(c));
    return 1;
}
static int c_getplayinganimbysequencetype(const FMECall *c, double *r) {
    ARGS(2);
    if (a[0].u > 7) return 1;
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[1], -1)), s = ad ? rds32(ad + 0xe0 + 4 * a[0].u) : 0;
    if (s) *r = attributes(s, ad, SEQ_GROUP(s), mod_of(c));
    return 1;
}
static int c_getanimpathbysequencetype(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t ad = a[0].u <= 7 ? anim_data(c->this_obj, opt_int(&a[1], -1)) : 0,
             s = ad ? rds32(ad + 0xe0 + 4 * a[0].u) : 0;
    ret_str(c, r, s && SEQ_NAME(s) ? SEQ_NAME(s) : "");
    return 1;
}
// the KF files the actor would play for a group with its weapon now: the overrides that pass, else the game's own
static int c_getanimationsbyanimgroup(const FMECall *c, double *r) {
    ARGS(2);
    if (!is_actor(c->this_obj)) return 1;
    ensure_scanned();
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[1], -1)), actor = c->this_obj;
    if (!ad) return 1;
    uint32_t wi = weapon_info(actor);
    uint32_t q[4] = {a[0].u & 0xff, wi, 0, ad};
    int full = (int)(fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xffff);
    uint32_t id = fme_arr_new(ARR_ARRAY, mod_of(c));
    Choice ch;
    pthread_mutex_lock(&reg_lock);
    int found = choose(ad, full, NULL, &ch);
    if (found) {
        Set *s = &sets[ch.set];
        for (int i = 0; i < s->nf; i++)
            if (s->f[i].group == full && !s->f[i].off && s->f[i].kind == K_NORMAL) {
                Val v = {.type = V_STR, .s = s->f[i].path};
                fme_arr_push(id, &v);
            }
    }
    pthread_mutex_unlock(&reg_lock);
    if (!found) {   // the game's: the group's sequence(s) in the map
        uint32_t out = gcalloc(1, 4), k[2] = {(uint32_t)full, out};
        if (fx->call_this(FNV_MAP_LOOKUP, AD_MAP(ad), 2, k) & 0xff) {
            uint32_t base = rds32(out);
            for (int i = 0; base && i < 64; i++) {
                uint32_t ia[1] = {(uint32_t)i}, s = fx->call_this(rds32(rds32(base) + 0x10), base, 1, ia);
                if (!s) break;
                Val v = {.type = V_STR, .s = (char *)(SEQ_NAME(s) ? SEQ_NAME(s) : "")};
                fme_arr_push(id, &v);
                if (fx->call_this(rds32(rds32(base) + 0xc), base, 0, NULL) & 0xff) break;   // a single
            }
        }
        gfree(out);
    }
    *r = id;
    return 1;
}
static int c_playgroupalt(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t actor = c->this_obj, ad = anim_data(actor, -1);
    if (!ad) return 1;
    uint32_t q[4] = {a[0].u & 0xff, weapon_info(actor), 0, ad};
    uint32_t full = fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xffff;
    int st = group_seq_type(full & 0xff);
    if (st < 0) return 1;
    uint32_t p[4] = {full, (uint32_t)opt_int(&a[1], 1), 0xffffffffu, (uint32_t)st};
    *r = fx->call_this(FNV_ANIM_PLAY_GROUP, ad, 4, p) != 0;
    return 1;
}
static int c_queuenextanim(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t ad = anim_data(c->this_obj, opt_int(&a[1], -1)), kf = load_kf(p);
    if (!ad || !kf) return 1;
    int g = (int)KF_GROUP(kf);
    if (g == 0xffff || nqueued >= 64) return 1;
    Queued *q = &queued[nqueued++];
    q->ad = ad;
    q->group = g;
    snprintf(q->path, sizeof q->path, "%s", p);
    *r = 1;
    return 1;
}
static int c_isanimqueued(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    for (int i = 0; i < nqueued; i++)
        if (!strcasecmp(queued[i].path, p) &&
            (queued[i].ad == anim_data(c->this_obj, 0) || queued[i].ad == anim_data(c->this_obj, 1)))
            *r = 1;
    return 1;
}
static int c_registercustomanimgroup(const FMECall *c, double *r) {
    ARGS(3);
    if (!a[0].s[0] || !a[1].u) return 1;
    uint32_t s = FORM_ID(a[1].u), cl = HAS(2) && a[2].u ? FORM_ID(a[2].u) : 0;
    for (int i = 0; i < ncustoms; i++)
        if (!strcasecmp(customs[i].name, a[0].s) && customs[i].script == s && customs[i].cleanup == cl) return 1;
    if (ncustoms >= 64) return 1;
    Custom *cu = &customs[ncustoms++];
    snprintf(cu->name, sizeof cu->name, "%s", a[0].s);
    cu->script = s;
    cu->cleanup = cl;
    *r = 1;
    (void)c;
    return 1;
}
static int c_thisanim(const FMECall *c, double *r) {
    ret_str(c, r, this_anim);
    return 1;
}
static int c_thisanimdir(const FMECall *c, double *r) {
    char d[600];
    snprintf(d, sizeof d, "%s", this_anim);
    char *s = strrchr(d, '\\');
    if (s)
        *s = 0;
    else
        d[0] = 0;
    ret_str(c, r, d);
    return 1;
}
// text keys: AddAnimTextKey / RemoveAnimTextKey / SetAnimTextKeys keep their keys with this file's text key reader;
// the KF's own key data (Hit, Eject...) isn't rewritten
static int c_addanimtextkey(const FMECall *c, double *r) {
    ARGS(3);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    pthread_mutex_lock(&key_lock);
    KeyInfo *ki = keys_named(p, 1);
    ki->extra_t = realloc(ki->extra_t, sizeof(float) * (size_t)(ki->extra_n + 1));
    ki->extra_s = realloc(ki->extra_s, sizeof(char *) * (size_t)(ki->extra_n + 1));
    ki->extra_t[ki->extra_n] = a[1].f;
    ki->extra_s[ki->extra_n++] = strdup(a[2].s);
    if (ki->has >= 0) key_add(ki, a[1].f, a[2].s);
    pthread_mutex_unlock(&key_lock);
    *r = 1;
    (void)c;
    return 1;
}
static int c_removeanimtextkey(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    pthread_mutex_lock(&key_lock);
    KeyInfo *ki = keys_named(p, 0);
    if (ki && (int)a[1].u >= 0 && (int)a[1].u < ki->extra_n) {
        free(ki->extra_s[a[1].u]);
        for (int i = (int)a[1].u; i < ki->extra_n - 1; i++)
            ki->extra_t[i] = ki->extra_t[i + 1], ki->extra_s[i] = ki->extra_s[i + 1];
        ki->extra_n--;
        ki->has = -1;
        ki->n = 0;
        *r = 1;
    }
    pthread_mutex_unlock(&key_lock);
    (void)c;
    return 1;
}
static int c_getanimtextkeytime(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    *r = -1;
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    if (!s) {
        uint32_t kf = load_kf(p);
        s = kf ? kf_seq(kf) : 0;
    }
    if (s) {
        float t[512];
        const char *ks[512];
        int n = seq_keys(s, t, ks, 512);
        for (int i = 0; i < n; i++)
            if (!strcasecmp(ks[i], a[1].s)) {
                *r = t[i];
                return 1;
            }
    }
    pthread_mutex_lock(&key_lock);   // keys added with AddAnimTextKey
    KeyInfo *ki = keys_named(p, 0);
    for (int i = 0; ki && i < ki->extra_n; i++)
        if (!strcasecmp(ki->extra_s[i], a[1].s)) {
            *r = ki->extra_t[i];
            break;
        }
    pthread_mutex_unlock(&key_lock);
    return 1;
}
static int c_getanimhandtype(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    *r = -1;
    uint32_t s = find_seq(c->this_obj, p, -1, NULL);
    if (s && SEQ_GROUP(s) != 0xffff) {
        *r = (SEQ_GROUP(s) >> 8) & 0xf;
        return 1;
    }
    char stem[200];
    snprintf(stem, sizeof stem, "%s", base_name(p));
    stem[strcspn(stem, "_ .")] = 0;
    int g = group_of_stem(stem);
    if (g >= 0) *r = (g >> 8) & 0xf;
    return 1;
}
// GetDirectoryFiles path [archive types]: loose files matching the wildcard (archives aren't searched here)
static int c_getdirectoryfiles(const FMECall *c, double *r) {
    ARGS(2);
    char rel[600];
    snprintf(rel, sizeof rel, "%s", a[0].s);
    for (char *q = rel; *q; q++)
        if (*q == '/') *q = '\\';
    char prefix_given[600];
    snprintf(prefix_given, sizeof prefix_given, "%s", rel);
    char full[700];
    if (starts_ci(rel, "data\\"))
        snprintf(full, sizeof full, "%s", rel);
    else
        snprintf(full, sizeof full, "Data\\%s", rel);
    char *slash = strrchr(full, '\\'), pattern[300] = "*";
    if (slash && (strchr(slash, '*') || strchr(slash, '?') || strchr(slash, '.'))) {
        snprintf(pattern, sizeof pattern, "%s", slash + 1);
        *slash = 0;
        char *ps = strrchr(prefix_given, '\\');
        if (ps)
            ps[1] = 0;
        else
            prefix_given[0] = 0;
    } else if (prefix_given[0] && prefix_given[strlen(prefix_given) - 1] != '\\')
        strcat(prefix_given, "\\");
    uint32_t id = fme_arr_new(ARR_ARRAY, mod_of(c));
    char host[1300];
    if (find_ci(full, host, sizeof host)) {
        DIR *d = opendir(host);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.' || fnmatch(pattern, e->d_name, FNM_CASEFOLD)) continue;
            char item[1000];
            snprintf(item, sizeof item, "%s%s", prefix_given, e->d_name);
            Val v = {.type = V_STR, .s = item};
            fme_arr_push(id, &v);
        }
        if (d) closedir(d);
    }
    *r = id;
    return 1;
}
static int c_getknvsesetting(const FMECall *c, double *r) {
    ARGS(1);
    Setting *s = setting_named(a[0].s);
    *r = s ? s->v : 0;
    (void)c;
    return 1;
}
static int c_setknvsesetting(const FMECall *c, double *r) {
    ARGS(2);
    if (!strcasecmp(a[0].s, "sLegacyAnimTimePaths") || !strcasecmp(a[0].s, "LegacyAnimTimePaths")) {
        snprintf(legacy_paths, sizeof legacy_paths, "%s", a[1].s);
        *r = 1;
        return 1;
    }
    Setting *s = setting_named(a[0].s);
    char *e;
    double v = strtod(a[1].s, &e);
    if (!s || e == a[1].s) return 1;
    s->v = v < s->lo ? s->lo : v > s->hi ? s->hi : v;
    if (s->is_bool) s->v = s->v != 0;
    *r = 1;
    (void)c;
    return 1;
}
static int c_knvsetogglesetting(const FMECall *c, double *r) {
    ARGS(1);
    Setting *s = setting_named(a[0].s);
    if (!s || !s->is_bool) return 1;
    s->v = !s->v;
    *r = s->v;
    (void)c;
    return 1;
}
// PlayAnimSequenceEx / SetAnimSequenceFrequencyAlt: a sequence a model carries (doors, activators): the controller
// manager on the reference's 3D (NiObjectNET's controller, +0xc; NiObject::GetRTTI is virtual 2)
static uint32_t ref_node(uint32_t ref) {
    uint32_t rs = ref ? rds32(ref + 0x64) : 0;
    return rs ? rds32(rs + 0x14) : 0;
}
static uint32_t find_manager(uint32_t node, const char *child) {
    if (!node) return 0;
    if (child && child[0]) {
        uint32_t g = gstrdup(child);
        uint32_t found = fx->call(0x004aae30u, 2, (uint32_t[]){node, g});   // NiNode lookup by name (cdecl)
        gfree(g);
        node = found;
        if (!node) return 0;
    }
    uint32_t ctl = rds32(node + 0xc);
    if (ctl && fx->call_this(rds32(rds32(ctl) + 8), ctl, 0, NULL) == NI_RTTI_CONTROLLER_MANAGER) return ctl;
    return 0;
}
static uint32_t named_seq(uint32_t mgr, const char *name) {
    uint32_t arr = mgr ? rds32(mgr + 0x38) : 0;
    uint16_t n = mgr ? rds16(mgr + 0x3e) : 0;
    for (uint32_t i = 0; arr && i < n; i++) {
        uint32_t s = rds32(arr + 4 * i);
        if (s && SEQ_NAME(s) && !strcmp(SEQ_NAME(s), name)) return s;
    }
    return 0;
}
static int c_playanimsequenceex(const FMECall *c, double *r) {
    ARGS(4);
    uint32_t mgr = find_manager(ref_node(c->this_obj), HAS(1) ? a[1].s : NULL), s = named_seq(mgr, a[0].s);
    if (!s || rds32(s + 0x44)) return 1;
    uint32_t q[6] = {s, (uint32_t)opt_int(&a[2], 0), 1, fbits(rdsf(s + 0x1c)), fbits(opt_float(&a[3], 0)), 0};
    *r = fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff;
    return 1;
}
static int c_setanimsequencefrequencyalt(const FMECall *c, double *r) {
    ARGS(3);
    uint32_t mgr = find_manager(ref_node(c->this_obj), HAS(2) ? a[2].s : NULL), s = named_seq(mgr, a[0].s);
    if (s) wrsf(s + 0x28, a[1].f), *r = 1;
    return 1;
}
static int c_isanimadditive(const FMECall *c, double *r);
static int c_setanimadditive(const FMECall *c, double *r);
static int c_setanimadditiveinterpsweightmult(const FMECall *c, double *r);
// ---- the idle and weapon commands ----
// the Animation a command's "player POV" argument names: 1 the player's third person, 2 the first person view, 0 (or
// another actor) the one the actor shows
static uint32_t pov_ad(uint32_t actor, int pov) {
    if (actor == player() && pov) return pov == 1 ? anim_data_3rd(actor) : pov == 2 ? anim_data_1st() : 0;
    return anim_data(actor, -1);
}
static uint32_t high_process(uint32_t actor) {
    uint32_t proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    return proc && rds32(proc + 0x28) == 0 ? proc : 0;
}
// sets the process's queued idle flags and has Actor::HandleQueuedAnimFlags act on them now
static void queue_idle_flag(uint32_t actor, uint32_t flag) {
    uint32_t proc = rds32(actor + 0x68);
    fx->call_this(rds32(rds32(proc) + 0x614), proc, 1, &flag);
    fx->call_this(0x008ba600u, actor, 0, NULL);
}
// ForcePlayIdle idle [pov]: plays the idle at once, as the game does for a queued one (AnimData::PlayIdle)
static int c_forceplayidle(const FMECall *c, double *r) {
    ARGS(2);
    uint32_t actor = c->this_obj, idle = a[0].u;
    if (!is_actor(actor) || !rds32(actor + 0x68) || !idle || FORM_TYPE(idle) != 0x48) return 1;
    uint32_t proc = rds32(actor + 0x68);
    fx->call_this(rds32(rds32(proc) + 0x71c), proc, 1, &idle);   // the queued idle, which IsIdlePlayingEx reads
    uint32_t ad = pov_ad(actor, opt_int(&a[1], 0));
    if (!ad) return 1;
    uint32_t p[4] = {idle, actor, rds8(idle + 0x38) & 0x3fu, 3};
    fx->call_this(0x00497f20u, ad, 4, p);
    *r = 1;
    return 1;
}
// ForceStopIdle [pov]
static int c_forcestopidle(const FMECall *c, double *r) {
    ARGS(1);
    uint32_t actor = c->this_obj, ad = is_actor(actor) ? pov_ad(actor, opt_int(&a[0], 0)) : 0;
    if (!ad) return 1;
    uint32_t p[2] = {1, 0};
    fx->call_this(0x00498910u, ad, 2, p);   // AnimData's idle stop
    *r = 1;
    return 1;
}
// CreateIdleAnimForm path [sequence type]: a new idle form playing that KF, for this session
static int c_createidleanimform(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    int type = opt_int(&a[1], 7);   // the special idle sequence
    uint32_t idle = fx->alloc(0x54);
    if (!idle) return 1;
    memset(fx->g2h(idle), 0, 0x54);
    fx->call_this(0x005fe040u, idle, 0, NULL);   // TESIdleForm's constructor
    size_t n = strlen(p) + 1;
    uint32_t gs = fx->alloc((uint32_t)n);
    if (gs) {
        memcpy(fx->g2h(gs), p, n);
        fx->call_this(rds32(rds32(idle + 0x18) + 0x18), idle + 0x18, 1, &gs);   // TESModel::SetModelPath
        fx->free(gs);
    }
    wrs8(idle + 0x38, (uint8_t)(0x40 + type));
    uint32_t id = FORM_ID(idle);
    *r = 0;
    memcpy(r, &id, 4);
    return 1;
}
// EjectWeapon: a ranged weapon's eject animation, at once
static int c_ejectweapon(const FMECall *c, double *r) {
    *r = 0;
    uint32_t actor = c->this_obj, w = is_actor(actor) && rds32(actor + 0x68) ? weapon_of(actor) : 0;
    if (w && rds8(w + 0xf4) > 2) queue_idle_flag(actor, 0x20000);   // not melee
    return 1;
}
// ForceFireWeapon: the actor's next attack group, at once
static int c_forcefireweapon(const FMECall *c, double *r) {
    *r = 0;
    uint32_t actor = c->this_obj, ad = is_actor(actor) && rds32(actor + 0x68) ? anim_data_3rd(actor) : 0;
    if (!ad) return 1;
    uint32_t zero = 0, g;
    switch ((char)fx->call_this(0x00495e40u, ad, 1, &zero)) {   // the a: key's attack
    case '3': g = 0x26; break;
    case '4': g = 0x2c; break;
    case '5': g = 0x32; break;
    case '6': g = 0x38; break;
    case '7': g = 0x3e; break;
    case '8': g = 0x44; break;
    case 'l': g = 0x1a; break;
    default: {
        uint32_t w = weapon_of(actor);
        g = w && rds8(w + 0x11d) != 0xff ? rds8(w + 0x11d) : 0x20;   // the weapon's attack animation, else AttackRight
    }
    }
    wrs32(actor + 0x110, g);
    queue_idle_flag(actor, 1);
    *r = 1;
    return 1;
}
// EraseCurrentAnimAction: the process forgets its current action and its sequence
static int c_erasecurrentanimaction(const FMECall *c, double *r) {
    *r = 0;
    uint32_t proc = high_process(c->this_obj);
    if (!proc) return 1;
    wrs16(proc + 0x2ec, 0xffff);
    wrs32(proc + 0x2f0, 0);
    *r = 1;
    return 1;
}
// CanFireWeapon: whether an attack would start now (the player's controls, the actor's state, ammo, and where the
// weapon sequence is: an aim fully in, or an attack past its stop)
static int c_canfireweapon(const FMECall *c, double *r) {
    *r = 0;
    uint32_t actor = c->this_obj, proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    if (!proc) return 1;
    uint32_t pl = player();
    int is_pl = actor == pl;
    if (is_pl) {
        uint32_t im = rds32(0x011d8a80u);
        if ((im && rds8(im + 0xc) == 2) || (rds8(pl + 0x680) & 8)) return 1;
    }
    if (rds32(actor + 0x108) != 0) return 1;   // dead, dying, unconscious...
    uint32_t hp = rds32(proc + 0x28) == 0 ? proc : 0;
    if (hp) {
        int16_t act = (int16_t)rds16(hp + 0x2ec);
        if (act == 9 || act == 10) return 1;   // reloading
    }
    if (!(fx->call_this(0x008a16d0u, actor, 0, NULL) & 0xff)) return 1;   // weapon not drawn
    uint32_t w = weapon_of(actor);
    if (w && rds8(w + 0xf4) > 2 && rds32(proc + 0x28) <= 1) {   // a ranged weapon needs a round
        uint32_t ammo = rds32(proc + 0x118);
        if (ammo && rds32(ammo + 4) == 0) return 1;
    }
    uint32_t ad = anim_data(actor, -1), seq = ad ? rds32(ad + 0xe0 + 4 * 4) : 0, g = seq ? rds32(seq + 0x74) : 0;
    if (!g) return 1;
    unsigned id = rds16(g + 0x10) & 0xff;
    groups_init();
    if (id < NGROUPS && !strncasecmp(group_names[id], "Aim", 3)) {   // Aim .. AimISDown: fully in
        if (rds32(seq + 0x44) != 1) return 1;
        for (int k = 5; k <= 6; k++) {
            uint32_t ps = rds32(ad + 0xe0 + 4 * k);
            if (ps && rds32(ps + 0x44) != 1) return 1;
        }
    } else if (fx->call_this(0x004937e0u, g, 0, NULL) & 0xff) {   // an attack
        int loop = id >= 0x4a && id <= 0x55;   // attack loops and spins go on
        if (!loop && rds32(ad + 0x5c + 4 * 4) != 3) return 1;   // the next attack starts at its stop
    } else
        return 1;
    *r = 1;
    return 1;
}
static int c_does_nothing(const FMECall *c, double *r) {   // as the original: done, not missing
    (void)c;
    *r = 0;
    return 1;
}
static int c_zero(const FMECall *c, double *r) {
    (void)c;
    *r = 0;
    return 1;
}
static int c_minus_one(const FMECall *c, double *r) {
    (void)c;
    *r = -1;
    return 1;
}

static void fixed_string_set(uint32_t at, const char *text);
// SetAnimTextKeys (fme_expr.c reads its arguments): the sequence's text keys become these, and the game reads them
// again for its anim group (TESAnimGroup's key times, a:, prn:...) as it does when a KF loads. Not while it plays.
int fme_knvse_set_text_keys(uint32_t ref, const char *path, int n, const float *t, const char *const *s, int pov) {
    char p[600];
    snprintf(p, sizeof p, "%s", path);
    for (char *q = p; *q; q++)
        if (*q == '/') *q = '\\';
    uint32_t seq = 0;
    if (ref && is_actor(ref)) {
        seq = find_seq(ref, p, pov, NULL);
        if (!seq) seq = actor_sequence(anim_data(ref, pov), p);
    } else {
        uint32_t kf = load_kf(p);
        seq = kf ? kf_seq(kf) : 0;
    }
    if (!seq) {
        kerr("SetAnimTextKeys: animation not found: %s", p);
        return 0;
    }
    if (rds32(seq + 0x44) != 0) {
        kerr("SetAnimTextKeys: %s is playing; text keys can only be set while it does not", p);
        return 0;
    }
    uint32_t tk = rds32(seq + 0x20);
    if (tk < 0x10000) return 0;
    uint32_t arr = n ? fx->alloc(8u * (uint32_t)n) : 0;
    if (n && !arr) return 0;
    for (int i = 0; i < n; i++) {
        wrsf(arr + 8u * i, t[i]);
        wrs32(arr + 8u * i + 4, 0);
        fixed_string_set(arr + 8u * i + 4, s[i]);
    }
    uint32_t old_n = rds32(tk + 0xc), old_arr = rds32(tk + 0x10), grp = rds32(seq + 0x74);
    wrs32(tk + 0xc, (uint32_t)n);
    wrs32(tk + 0x10, arr);
    if (grp >= 0x10000) {
        // the game makes the anim group from the sequence named for its group, as a KF has it when it loads
        uint32_t info = 0x011977d8u + 0x24u * (rds16(grp + 0x10) & 0xff), gname = rds32(info);
        uint32_t name = rds32(seq + 8);
        if (name >= 0x10000) __atomic_fetch_add((uint32_t *)gp(name - 8), 1, __ATOMIC_SEQ_CST);
        if (gname >= 0x10000) fixed_string_set(seq + 8, (const char *)gp(gname));
        wrs32(seq + 0x74, 0);
        uint32_t gs = gstrdup(p), a[2] = {seq, gs};
        uint32_t ng = fx->call(0x005f3a20u, 2, a);   // TESAnimGroup::Init
        gfree(gs);
        uint32_t tmp = rds32(seq + 8);
        wrs32(seq + 8, name);
        if (tmp >= 0x10000 && tmp != name) __atomic_fetch_sub((uint32_t *)gp(tmp - 8), 1, __ATOMIC_SEQ_CST);
        if (!ng) {   // the game refused the keys: as they were
            wrs32(tk + 0xc, old_n);
            wrs32(tk + 0x10, old_arr);
            wrs32(seq + 0x74, grp);
            kerr("SetAnimTextKeys: the game could not read the text keys given for %s", p);
            return 0;
        }
        wrs32(ng + 4, rds32(ng + 4) + 1);   // the sequence's reference; the old group keeps its own (others may hold it)
        wrs32(seq + 0x74, ng);
    }
    pthread_mutex_lock(&key_lock);
    const char *sn = SEQ_NAME(seq);
    KeyInfo *ki = sn ? keys_named(sn, 0) : NULL;
    if (ki) {
        ki->has = -1;
        ki->n = 0;
    }
    pthread_mutex_unlock(&key_lock);
    return 1;
}
static int c_getaniminterppriority(const FMECall *c, double *r);
static int c_setaniminterppriority(const FMECall *c, double *r);
static int c_copyanimpriorities(const FMECall *c, double *r);
int fme_knvse_setanimtextkeys(const FMECall *c, double *r);   // fme_expr.c
// ---- the table: kNVSE's commands as it registers them (opcode base 0x3920), with their parameter types ----
// return: 0 number, 1 form, 2 string, 3 array. Parameters: hex bytes of the game's types, 0x80 for optional ones
// (00 string, 01 integer, 02 float, 0a animation group, 3d any form).
static const struct {
    const char *name, *alias;
    int ret, ref;
    const char *params;
    FMEExecute fn;
} impl[] = {
    {"ForcePlayIdle", "", 0, 1, "3d81", c_forceplayidle},
    {"SetWeaponAnimationPath", "", 0, 0, "3d010100", c_setweaponanimationpath},
    {"SetActorAnimationPath", "", 0, 0, "01010081bd81", c_setactoranimationpath},
    {"PlayAnimationPath", "", 0, 1, "0081", c_playanimationpath},
    {"ForceStopIdle", "", 0, 1, "81", c_forcestopidle},
    {"kNVSEReset", "", 0, 0, "", c_knvsereset},
    {"PlayGroupAlt", "", 0, 1, "0a81", c_playgroupalt},
    {"CreateIdleAnimForm", "", 1, 0, "0081", c_createidleanimform},
    {"EjectWeapon", "", 0, 1, "", c_ejectweapon},
    {"GetPlayingAnimBySequenceType", "GetAnimByType", 3, 1, "0181", c_getplayinganimbysequencetype},
    {"GetPlayingAnimSequencePaths", "GetAnimsByType", 3, 1, "81", c_getplayinganimsequencepaths},
    {"GetAnimationAttributes", "GetAnimAttrs", 3, 0, "00", c_getanimationattributes},
    {"GetAnimationsByAnimGroup", "GetAnimsByGroup", 3, 1, "0a81", c_getanimationsbyanimgroup},
    {"ForceFireWeapon", "", 0, 1, "", c_forcefireweapon},
    {"SetAnimTextKeys", "", 0, 0, "", fme_knvse_setanimtextkeys},   // NVSE expression arguments (fme_expr.c)
    {"EraseCurrentAnimAction", "", 0, 1, "", c_erasecurrentanimaction},
    {"SetAnimCurrentTime", "", 0, 1, "0002", c_setanimcurrenttime},
    {"CopyAnimationsToForm", "", 0, 0, "3d3d", c_copyanimationstoform},
    {"IsAnimSequencePlaying", "", 0, 1, "00", c_isanimsequenceplaying},
    {"ActivateAnim", "", 0, 1, "00818181828280", c_activateanim},
    {"DeactivateAnim", "", 0, 1, "0082", c_deactivateanim},
    {"CrossFadeAnims", "", 0, 1, "000081828181828280", c_crossfadeanims},
    {"BlendToAnimFromPose", "", 0, 1, "008182828180", c_blendtoanimfrompose},
    {"BlendToAnim", "", 0, 1, "000081828282828180", c_blendtoanim},
    {"SetAnimWeight", "", 0, 0, "0002", c_setanimweight},
    {"SetGlobalAnimTime", "", 0, 1, "0281", c_setglobalanimtime},
    {"GetGlobalAnimTime", "", 0, 1, "81", c_getglobalanimtime},
    {"GetAnimCurrentTime", "", 0, 1, "00", c_getanimcurrenttime},
    {"RegisterCustomAnimGroup", "", 0, 0, "003dbd", c_registercustomanimgroup},
    {"QueueNextAnim", "", 0, 1, "0081", c_queuenextanim},
    {"IsAnimQueued", "", 0, 1, "00", c_isanimqueued},
    {"GetAnimInterpPriority", "", 0, 0, "0000", c_getaniminterppriority},
    {"SetAnimInterpPriority", "", 0, 0, "000001", c_setaniminterppriority},
    {"AddAnimTextKey", "", 0, 0, "000200", c_addanimtextkey},
    {"RemoveAnimTextKey", "", 0, 0, "0001", c_removeanimtextkey},
    {"CopyAnimPriorities", "", 0, 1, "0000", c_copyanimpriorities},
    {"IsAnimPlayingAlt", "", 0, 1, "0a", c_isanimplayingalt},
    {"SetAnimDestFrame", "", 0, 1, "000281", c_setanimdestframe},
    {"GetAnimPathBySequenceType", "GetAnimPathByType", 2, 1, "0181", c_getanimpathbysequencetype},
    {"GetAnimHandType", "", 0, 1, "00", c_getanimhandtype},
    {"GetAnimTextKeyTime", "", 0, 1, "0000", c_getanimtextkeytime},
    {"SetAnimAdditive", "", 0, 1, "0081808281", c_setanimadditive},
    {"ThisAnim", "", 2, 0, "", c_thisanim},
    {"ThisAnimDir", "", 2, 0, "", c_thisanimdir},
    {"GetAnimWeight", "", 0, 1, "00", c_getanimweight},
    {"GetDirectoryFiles", "", 3, 0, "0081", c_getdirectoryfiles},
    {"GetActiveAnims", "", 3, 1, "81", c_getactiveanims},
    {"IsAnimAdditive", "", 0, 1, "00", c_isanimadditive},
    {"SetAnimCycleType", "", 0, 1, "000181", c_setanimcycletype},
    {"SetAnimAdditiveInterpsWeightMult", "", 0, 1, "0000020181", c_setanimadditiveinterpsweightmult},
    {"GetAnimMovementSpeedMult", "", 0, 1, "", c_getanimmovementspeedmult},
    {"CloneAnimation", "", 0, 1, "", c_does_nothing},   // kNVSE's does nothing either
    {"PlayAnimSequenceEx", "", 0, 1, "00808182", c_playanimsequenceex},
    {"SetAnimSequenceFrequencyAlt", "", 0, 1, "000280", c_setanimsequencefrequencyalt},
    {"LoadAnimation", "LoadAnim", 0, 1, "0001", c_loadanimation},
    {"CanFireWeapon", "", 0, 1, "", c_canfireweapon},
    {"GetkNVSESetting", "", 0, 0, "00", c_getknvsesetting},
    {"SetkNVSESetting", "", 0, 0, "0000", c_setknvsesetting},
    {"kNVSEToggleSetting", "", 0, 0, "00", c_knvsetogglesetting},
    {"SetFormAnimationPath", "", 0, 0, "3d01010081bd81", c_setformanimationpath},
};
static uint8_t ret_of[0x8000];
int fme_knvse_ret_type(uint16_t op) {
    return op >= 0x3920 && op < 0x3920 + sizeof impl / sizeof impl[0] ? ret_of[op] : -1;
}
int fme_knvse_impl(const char *name, uint16_t op, FMECommand *cmd, FMEParam *p) {
    if (!fx) fx = fme_api();
    if (op < 0x3920 || op >= 0x3920 + sizeof impl / sizeof impl[0]) return 0;
    size_t i = op - 0x3920u;
    if (strcasecmp(impl[i].name, name) || !impl[i].params) return 0;
    int n = 0;
    for (const char *h = impl[i].params; h[0] && h[1] && n < 22; h += 2) {
        unsigned b;
        sscanf(h, "%2x", &b);
        p[n++] = (FMEParam){"", b & 0x7f, (b & 0x80) != 0};
    }
    cmd->nparams = n;
    cmd->params = p;
    cmd->execute = impl[i].fn;
    cmd->short_name = impl[i].alias;
    cmd->needs_ref = impl[i].ref;
    ret_of[op] = (uint8_t)impl[i].ret;
    return impl[i].fn == fme_knvse_setanimtextkeys ? 2 : 1;   // 2: its arguments are NVSE expressions
}
int fme_knvse_is_expr(uint16_t op) {
    return op >= 0x3920 && op < 0x3920 + sizeof impl / sizeof impl[0] && impl[op - 0x3920u].fn == fme_knvse_setanimtextkeys;
}
int fme_knvse_has(const char *name) {
    for (size_t i = 0; i < sizeof impl / sizeof impl[0]; i++)
        if (!strcasecmp(impl[i].name, name)) return impl[i].fn != c_zero && impl[i].fn != c_minus_one;
    return 0;
}

// ---- once a frame (fme.c): text keys, polled conditions, movement events ----
static void fixes_frame(void);
static void fix_trace(const char *what, const char *fmt, ...);
static uint32_t blend_frame, blend_stats[4], blend_makes, blend_evicts, blend_updates;   // stats: kept fading, left after fading, smoothed updates
void fme_knvse_frame(void) {
    if (!fx) fx = fme_api();
    if (!main_known) {
        main_thread = pthread_self();
        main_known = 1;
        settings_load();
    }
    ensure_scanned();
    if (!player()) return;
    keys_frame();
    poll_frame();
    moves_frame();
    actor_updates_frame();
    fixes_frame();
    if (++blend_frame % 600 == 0) {
        static double t0;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        double t = ts.tv_sec + ts.tv_nsec / 1e9;
        fix_trace("BlendSmoothing", "kept fading %u, left after fading or coming back %u (%u late), smoothed updates %u, records made %u (%u over others), updates %u; %.1f fps",
                  blend_stats[0], blend_stats[1], blend_stats[3], blend_stats[2], blend_makes, blend_evicts, blend_updates, t0 > 0 ? 600 / (t - t0) : 0.0);
        t0 = t;
    }
}
// a save loaded: the actors' animation data are new
void fme_knvse_on_load(void) {
    memset(picks, 0, sizeof picks);
    memset(conds, 0, sizeof conds);
    nmoves = 0;
    npolled = 0;
    nqueued = 0;
    pthread_mutex_lock(&key_lock);
    ntracks = 0;
    pthread_mutex_unlock(&key_lock);
}

// ---- engine fixes: kNVSE's [Anim Fixes] / [Blend Fixes] / [Engine Fixes] settings, written here at the same game
// sites (hooks.txt). Each one is on while its setting is (GetkNVSESetting / SetkNVSESetting / kNVSE.ini), and changes
// take effect at once.
static int fix_on(Setting **cache, const char *name) {
    if (!*cache) *cache = setting_named(name);
    return *cache && (*cache)->v != 0;
}
#define FIX_ON(name) ({ static Setting *s_; fix_on(&s_, name); })
static void fix_trace(const char *what, const char *fmt, ...) {   // FME_TRACE_KNVSE: the first few times each fix acts
    static int tr = -1;
    if (tr < 0) tr = getenv("FME_TRACE_KNVSE") != NULL;
    if (!tr) return;
    char b[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (!fx) fx = fme_api();
    fx->log("kNVSE fix %s: %s", what, b);
}

// bFixIdleStrafing: PlayerCharacter's movement update (0x9ea0c8) leaves out strafing and turning while the player's
// anim action is an idle (13 or 14). The hook skips that test.
int fme_knvse_fix_idle_strafe(void) {
    return FIX_ON("bFixIdleStrafing");
}

// bFixBlendAnimMultipliers: AnimData::TransitionToSequence (0x4951d2, before it sets the new sequence's time) keeps the
// group's whole blend time when the animation is sped up (fire rate, reload or equip speed, movement speed), so a fast
// animation spends much of its length blending. The blend time (local at ebp-0x34) is divided by that speed.
static float group_speed(uint32_t ad, unsigned base) {
    static int fwd = -2, turn_r, equip, unequip, counter, rel_a, rel_z;
    if (fwd == -2) {
        groups_init();
        fwd = group_named("Forward"), turn_r = group_named("TurnRight"), equip = group_named("Equip");
        unequip = group_named("Unequip"), counter = group_named("Counter");
        rel_a = group_named("ReloadA"), rel_z = group_named("ReloadZ");
    }
    if (fwd < 0) return 1;
    int b = (int)base;
    if (b >= fwd && b <= turn_r) return rdsf(ad + 0x10c);   // movement speed
    if (b == equip || b == unequip) return rdsf(ad + 0x11c);   // equip speed
    if (b > equip && b <= counter) return rdsf(ad + 0x110);   // attacks and aims: fire rate
    if (rel_a >= 0 && b >= rel_a && b <= rel_z) return rdsf(ad + 0x118);   // reload speed
    return 1;
}
void fme_knvse_fix_blend_mult(CPU *c, uint32_t seq) {
    if (!FIX_ON("bFixBlendAnimMultipliers")) return;
    uint32_t ad = rds32(c->ebp - 0x5c), blend = c->ebp - 0x34;
    unsigned gid = SEQ_GROUP(seq);
    if (!ad || gid == 0xffff) return;
    float m = group_speed(ad, gid & 0xff);
    if (m > 1 && m < 100) {
        static int n;
        if (n++ < 20) fix_trace("BlendAnimMultipliers", "%s blend %.3f / %.2f", SEQ_NAME(seq), rdsf(blend), m);
        wrsf(blend, rdsf(blend) / m);
    }
}

// bFixLoopingReloads: the next round of a looping reload (0x8babca for NPCs, 0x948cec for the player) asks
// AnimData::GetNearestGroupID for a group built from the stance the reload started in, so sneaking or standing up
// mid-reload picks a variant that doesn't fit (a swim group while crouched). The group asked for is rebuilt from its
// base group and the actor's current weapon and stance (Actor::GetAnimGroupId).
void fme_knvse_fix_reload_group(CPU *c, uint32_t ad) {
    if (!FIX_ON("bFixLoopingReloads") || !ad) return;
    if (!fx) fx = fme_api();
    uint32_t actor = AD_ACTOR(ad), wi = is_actor(actor) ? weapon_info(actor) : 0;
    if (!wi) return;
    uint32_t arg = c->esp, base = rds32(arg) & 0xff;
    uint32_t q[4] = {base, wi, 0, ad};
    uint32_t full = fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xffff;
    if (full != 0xff && full != 0xffff) {
        static int n;
        if (n++ < 20) fix_trace("LoopingReloads", "%08X group %04X -> %04X", FORM_ID(actor), rds32(arg) & 0xffff, full);
        wrs32(arg, full);
    }
}

// bFixReloadStartAllowReloadTweak: the player's reload handling (0x8956be) reads the reload start's time while it is
// the destination of a transition (state 5), where the game answers with a time that doesn't move, so the reload
// start stalls (seen with mods that allow reloading during an attack). The sequence's own last time is used then.
int fme_knvse_fix_reload_start(uint32_t seq, float *t) {
    if (!seq || rds32(seq + 0x44) != 5 || !FIX_ON("bFixReloadStartAllowReloadTweak")) return 0;
    *t = rdsf(seq + 0x3c);
    return 1;
}

// bFixAimUpDownVariants: AnimSequenceMultiple::GetCorrespondingSequence (0x48f500) finds the aim up / down KF that goes
// with the playing aim KF. With several KFs for a group (or the same file in two archives) it can return the wrong one,
// or none. Here the KF is found by its file name: "Up" or "Down" put before the first '_' of the name, else before the
// extension (2haaim_b.kf -> 2haaimUp_b.kf). No match: the game's own lookup runs.
int fme_knvse_fix_up_down(CPU *c, uint32_t multiple, uint32_t *out) {
    if (!FIX_ON("bFixAimUpDownVariants")) return 0;
    uint32_t seq = rds32(c->esp + 4), layer = rds32(c->esp + 8);
    const char *name = seq ? SEQ_NAME(seq) : NULL;
    if (!name || !*name) return 0;
    const char *b = base_name(name), *ins = strchr(b, '_');
    if (!ins) ins = strrchr(b, '.');
    if (!ins) ins = b + strlen(b);
    const char *add = layer == 5 ? "Up" : layer == 6 ? "Down" : "";
    char want[300];
    snprintf(want, sizeof want, "%.*s%s%s", (int)(ins - b), b, add, ins);
    uint32_t list = rds32(multiple + 4), node = list >= 0x10000 ? rds32(list) : 0;   // DList {first, last, count}
    for (int i = 0; node >= 0x10000 && i < 256; i++, node = rds32(node)) {   // node {next, prev, data}
        uint32_t s = rds32(node + 8);
        const char *n = s >= 0x10000 ? SEQ_NAME(s) : NULL;
        if (n && !strcasecmp(base_name(n), want)) {
            static int cnt;
            if (cnt++ < 20) fix_trace("AimUpDownVariants", "%s -> %s", name, n);
            *out = s;
            return 1;
        }
    }
    return 0;
}

// ---- engine fixes applied as a KF loads: KFModel's sequence setup asks the sequence for its name (0x43b838) before the
// game reads the text keys into its anim group, so text keys and the name fixed there are what the game then uses.
// Strings are the game's NiFixedStrings: made with NiGlobalStringTable::AddString (0xa5b690, cdecl, the new handle
// holds one reference) and let go by taking one off the count kept 8 bytes before the text.
#define FNV_ADD_STRING 0x00a5b690u
static void fixed_string_set(uint32_t at, const char *text) {
    uint32_t g = gstrdup(text), h = fx->call(FNV_ADD_STRING, 1, &g), old = rds32(at);
    gfree(g);
    if (!h) return;
    wrs32(at, h);
    if (old >= 0x10000) __atomic_fetch_sub((uint32_t *)gp(old - 8), 1, __ATOMIC_SEQ_CST);
}
static int kf_keys(uint32_t seq, uint32_t *arr) {   // NiTextKeyExtraData at +0x20: count +0xc, keys {time, text} +0x10
    uint32_t tk = rds32(seq + 0x20);
    if (tk < 0x10000) return 0;
    uint32_t n = rds32(tk + 0xc);
    *arr = rds32(tk + 0x10);
    return *arr >= 0x10000 && n < 4096 ? (int)n : 0;
}
static int kf_no_fix(uint32_t seq) {   // a "noFix" text key: the KF's author wants it as it is
    uint32_t arr;
    int n = kf_keys(seq, &arr);
    for (int i = 0; i < n; i++) {
        const char *t = gp(rds32(arr + 8 * i + 4));
        if (t && !strcasecmp(t, "noFix")) return 1;
    }
    return 0;
}
static void stem_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", base_name(path));
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

// bFixWrongAnimName: the game names a KF's sequence for its plain anim group ("ReloadA", "Aim", "Idle"); an
// AnimGroupOverride KF carrying another name ("Take 001", a copy's old name) gets the wrong anim group or none. It is
// renamed for the group its file name stands for ("2hrreloada_b.kf" -> "ReloadA").
static int stem_group(const char *stem) {   // like group_of_stem, also with the "mt" of plain animations
    int g = group_of_stem(stem);
    if (g < 0 && starts_ci(stem, "mt")) g = group_of_stem(stem + 2);
    return g;
}
static void fix_kf_name(uint32_t seq, const char *path) {
    if (!FIX_ON("bFixWrongAnimName") || !strcasestr(path, "animgroupoverride")) return;
    const char *name = SEQ_NAME(seq);
    char stem[200];
    stem_of(path, stem, sizeof stem);
    stem[strcspn(stem, "_ ")] = 0;
    int g = stem_group(stem);
    if (g < 0) return;
    const char *want = group_names[g & 0xff];
    if (!want[0] || (name && !strcasecmp(name, want))) return;
    fix_trace("WrongAnimName", "%s: sequence \"%s\" renamed %s", path, name ? name : "", want);
    fixed_string_set(seq + 8, want);
}

// bFixShortGaitBlend: walks and runs (Forward ... FastRight) with a Blend / BlendIn / BlendOut text key under 6 frames
// snap the body and weapon into and out of the gait. Those keys are raised to 6 frames. _start / _stop KFs, which set
// their own blends, are left alone.
static void fix_short_gait_blend(uint32_t seq, const char *path) {
    if (!FIX_ON("bFixShortGaitBlend")) return;
    static int fwd = -2, fast_r;
    if (fwd == -2) groups_init(), fwd = group_named("Forward"), fast_r = group_named("FastRight");
    const char *name = SEQ_NAME(seq);
    char cut[200], stem[200];
    snprintf(cut, sizeof cut, "%s", name ? name : "");
    cut[strcspn(cut, "_ ")] = 0;
    int g = stem_group(cut);
    if (g < 0 || fwd < 0 || (g & 0xff) < fwd || (g & 0xff) > fast_r) return;
    stem_of(path, stem, sizeof stem);
    if (strcasestr(stem, "_start") || strcasestr(stem, "_stop")) return;
    uint32_t arr;
    int n = kf_keys(seq, &arr);
    static const char *pre[] = {"BlendIn:", "BlendOut:", "Blend:"};
    for (int i = 0; i < n; i++) {
        const char *t = gp(rds32(arr + 8 * i + 4));
        if (!t) continue;
        char out[1024];
        size_t o = 0;
        int changed = 0;
        for (const char *line = t; *line && o < sizeof out - 16;) {
            const char *end = strchr(line, '\n');
            size_t len = end ? (size_t)(end - line) + 1 : strlen(line);
            int p = -1;
            for (int k = 0; k < 3 && p < 0; k++)
                if (!strncasecmp(line, pre[k], strlen(pre[k]))) p = k;
            size_t num = p >= 0 ? strlen(pre[p]) : 0, num_end = num;
            if (p >= 0 && num < len && line[num] == ' ') num++, num_end = num;
            int frames = 0;
            while (p >= 0 && num_end < len && isdigit((unsigned char)line[num_end])) {
                if (frames < 6) frames = frames * 10 + (line[num_end] - '0');
                num_end++;
            }
            if (p < 0 || frames == 0 || frames >= 6 || o + len + 4 >= sizeof out) {
                if (o + len >= sizeof out) break;
                memcpy(out + o, line, len), o += len;
            } else {
                memcpy(out + o, line, num), o += num;
                out[o++] = '6';
                memcpy(out + o, line + num_end, len - num_end), o += len - num_end;
                changed = 1;
            }
            line += len;
        }
        out[o] = 0;
        if (changed && o == strlen(out)) {
            fix_trace("ShortGaitBlend", "%s: \"%s\" -> \"%s\"", path, t, out);
            fixed_string_set(arr + 8 * i + 4, out);
        }
    }
}
static void fix_end_time(uint32_t seq);
// the hook: sequence in ecx, the KF's file path is the setup function's first argument
void fme_knvse_fix_kf_load(CPU *c, uint32_t seq) {
    if (!fx) fx = fme_api();
    const char *path = gp(rds32(c->ebp + 8));
    if (!seq || !path || !rds32(seq + 0x20) || kf_no_fix(seq)) return;
    fix_kf_name(seq, path);
    fix_short_gait_blend(seq, path);
    fix_end_time(seq);
}

// bFixModReloadAnims: whether a reload loops (TESObjectWEAP::IsReloadLoop, 0x4938c0) is decided from the weapon's base
// reload anim only, while with an Increase Clip Capacity mod the game plays the mod's reload anim
// (TESObjectWEAP::GetReloadAnimGroup, 0x51e2a0). When the two disagree, a looping path asks for a group that isn't there
// or a looping mod reload plays once. At each place the game asks, the answer is taken from the anim that plays: the
// weapon's reload anim (+0x103) or, with the clip mod, its mod reload anim (+0x1a1, 0xff for none); reloads W ... Z
// (19 ... 22) loop. The clip mod is the weapon info's mod effect 2 (ContChangesEntry::HasWeaponMod, 0x4bda70).
#define FNV_HAS_WEAPON_MOD 0x004bda70u
static int has_clip_mod(uint32_t wi) {
    if (wi < 0x10000) return 0;
    uint32_t a = 2;
    return (fx->call_this(FNV_HAS_WEAPON_MOD, wi, 1, &a) & 0xff) != 0;
}
static int reload_loops(uint32_t weapon, int clip_mod) {
    unsigned anim = rds8(weapon + 0x103), mod = rds8(weapon + 0x1a1);
    if (clip_mod && mod != 0xff) anim = mod;
    return anim >= 19 && anim <= 22;
}
// how: 0 the clip mod is given (the caller's argument), 1 it comes from this actor's weapon, 2 from the player's.
// Returns the answer, or -1 to keep the game's.
int fme_knvse_fix_reload_loop(CPU *c, uint32_t weapon, int how, uint32_t v) {
    if (weapon < 0x10000 || FORM_TYPE(weapon) != 0x28 || !FIX_ON("bFixModReloadAnims")) return -1;
    if (!fx) fx = fme_api();
    (void)c;
    int clip = how == 0 ? (int)(v & 0xff) != 0 : has_clip_mod(weapon_info(how == 2 ? player() : v));
    return reload_loops(weapon, clip);
}
// the group of a looping reload's end and next round (0x8bac17 NPCs, 0x8bacf1): the game passes no clip mod; it is
// set from the weapon info the caller holds
void fme_knvse_fix_reload_anim_group(CPU *c, uint32_t wi) {
    if (!FIX_ON("bFixModReloadAnims")) return;
    if (!fx) fx = fme_api();
    wrs32(c->esp, has_clip_mod(wi));
}

// ---- Gamebryo's blend data, as the fixes below read it ----
// NiControllerSequence: controlled blocks {interpolator +0, controller +4, NiBlendInterpolator* +8, blend index +0xc,
// priority +0xd} (0x10 each) at +0x14, their count at +0xc; ID tags (0x14 each, the bone's name first) at +0x18.
// NiBlendInterpolator: array size +0xd, interpolator count +0xe, high priority +0x10, next high priority +0x11, items
// {interpolator +0, weight +4, normalized weight +8, priority +0xc, ease spinner +0x10, update time +0x14} (0x18 each)
// at +0x14.
#define SEQ_NBLOCKS(s) rds32((s) + 0xc)
#define SEQ_BLOCK(s, i) (rds32((s) + 0x14) + 0x10u * (i))
#define SEQ_TAG_NAME(s, i) rds32(rds32((s) + 0x18) + 0x14u * (i))
static uint32_t seq_block_named(uint32_t seq, uint32_t name) {   // NiFixedStrings: one handle per text
    uint32_t n = SEQ_NBLOCKS(seq);
    if (!name || n > 1024 || rds32(seq + 0x14) < 0x10000 || rds32(seq + 0x18) < 0x10000) return 0;
    for (uint32_t i = 0; i < n; i++)
        if (SEQ_TAG_NAME(seq, i) == name) return SEQ_BLOCK(seq, i);
    return 0;
}

// ---- a sequence's bone priorities (its controlled blocks' priority, +0xd) ----
static uint32_t block_by_text(uint32_t seq, const char *name) {
    uint32_t n = SEQ_NBLOCKS(seq);
    if (n > 1024 || rds32(seq + 0x14) < 0x10000 || rds32(seq + 0x18) < 0x10000) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t t = SEQ_TAG_NAME(seq, i);
        if (t >= 0x10000 && !strcasecmp((const char *)gp(t), name)) return SEQ_BLOCK(seq, i);
    }
    return 0;
}
static uint32_t ref_or_kf_seq(uint32_t ref, const char *p) {   // the ref's sequence, else the KF's own
    uint32_t s = ref && is_actor(ref) ? find_seq(ref, p, -1, NULL) : 0;
    if (!s && !ref) {
        uint32_t kf = load_kf(p);
        s = kf ? kf_seq(kf) : 0;
    }
    return s;
}
// GetAnimInterpPriority path bone: -1 without one
static int c_getaniminterppriority(const FMECall *c, double *r) {
    ARGS(2);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    *r = -1;
    uint32_t s = ref_or_kf_seq(c->this_obj, p), b = s ? block_by_text(s, a[1].s) : 0;
    if (b) *r = rds8(b + 0xd);
    return 1;
}
// SetAnimInterpPriority path bone priority
static int c_setaniminterppriority(const FMECall *c, double *r) {
    ARGS(3);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    if (a[2].u > 255) return 1;
    uint32_t s = ref_or_kf_seq(c->this_obj, p), b = s ? block_by_text(s, a[1].s) : 0;
    if (!b) return 1;
    wrs8(b + 0xd, (uint8_t)a[2].u);
    *r = 1;
    return 1;
}
// CopyAnimPriorities from to: each bone of the first that the second also animates gets the first's priority; how
// many did
static int c_copyanimpriorities(const FMECall *c, double *r) {
    ARGS(2);
    char p1[600], p2[600];
    arg_path(&a[0], p1, sizeof p1);
    arg_path(&a[1], p2, sizeof p2);
    if (!is_actor(c->this_obj)) return 1;
    uint32_t src = find_seq(c->this_obj, p1, -1, NULL), dst = find_seq(c->this_obj, p2, -1, NULL);
    if (!src || !dst) return 1;
    uint32_t n = SEQ_NBLOCKS(src);
    if (n > 1024 || rds32(src + 0x14) < 0x10000 || rds32(src + 0x18) < 0x10000) return 1;
    int k = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t t = SEQ_TAG_NAME(src, i);
        uint32_t b = t >= 0x10000 ? block_by_text(dst, (const char *)gp(t)) : 0;
        if (!b) continue;
        wrs8(b + 0xd, rds8(SEQ_BLOCK(src, i) + 0xd));
        k++;
    }
    *r = k;
    return 1;
}

// bFixBlendSamePriority: when a weapon animation hands over to another of the same bone priority while an idle plays,
// Gamebryo blends only the two highest priorities on each bone, so the outgoing and incoming animations share one
// priority and the idle comes in as the second, and the bones flicker towards the idle. Right after the switch, on
// each bone where that is so, the incoming animation is lifted one priority above and the outgoing one becomes the
// second, so the two weapon animations blend with each other.
static void fix_same_priority(uint32_t src, uint32_t dest, uint32_t idle) {
    uint32_t n = SEQ_NBLOCKS(dest), nonaccum = 0;
    if (n > 1024 || rds32(dest + 0x14) < 0x10000 || rds32(dest + 0x18) < 0x10000) return;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = SEQ_BLOCK(dest, i), interp = rds32(b), blend = rds32(b + 8), name = SEQ_TAG_NAME(dest, i);
        int prio = (int8_t)rds8(b + 0xd);
        if (!interp || blend < 0x10000 || rds8(b + 0xd) == 0xff || rds8(blend + 0xe) <= 2) continue;
        const char *nm = gp(name);
        if (!nonaccum && nm && !strcmp(nm, "Bip01 NonAccum")) nonaccum = name;
        if (name == nonaccum) continue;
        uint32_t sb = seq_block_named(src, name), ib = seq_block_named(idle, name);
        if (!sb || !ib) continue;
        int high = (int8_t)rds8(blend + 0x10), next = (int8_t)rds8(blend + 0x11);
        if (prio != (int8_t)rds8(sb + 0xd) || (int8_t)rds8(ib + 0xd) != next || prio != high) continue;
        uint32_t items = rds32(blend + 0x14), count = rds8(blend + 0xd), mine = 0;
        for (uint32_t k = 0; k < count && !mine; k++)
            if (rds32(items + 0x18 * k) == interp) mine = items + 0x18 * k;
        if (!mine) continue;
        int old = (int8_t)rds8(mine + 0xc), lifted = old + 1;
        uint32_t src_interp = rds32(sb);
        wrs8(blend + 0x10, (uint8_t)lifted);
        wrs8(blend + 0x11, rds8(sb + 0xd));
        for (uint32_t k = 0; k < count; k++) {
            uint32_t it = items + 0x18 * k;
            if ((int8_t)rds8(it + 0xc) == old && rds32(it) != src_interp) wrs8(it + 0xc, (uint8_t)lifted);
        }
        static int t;
        if (t++ < 10) fix_trace("BlendSamePriority", "%s over %s on %s: priority %d -> %d", SEQ_NAME(dest), SEQ_NAME(src), nm ? nm : "?", old, lifted);
    }
}
// the four TransitionToSequence calls (hooks.txt): what was playing in the section before, and what plays after. Other
// paths jump to the instructions after these calls too, so a record is taken back only by the return from its own call
// (same call site, the stack as the call left it: its three arguments popped).
typedef struct {
    uint32_t ad, current, dest, esp, site, current_state, dest_state;
} Start;
static void fix_gait_switch(const Start *s);
static __thread Start starts[8];
static __thread int nstarts;
void fme_knvse_start_before(CPU *c, uint32_t ad, uint32_t site) {
    int t = (int)rds32(c->esp + 8);   // the section, or -1: the destination group's own
    uint32_t dest = rds32(c->esp);
    if (t < 0 && dest) {
        unsigned g = SEQ_GROUP(dest);
        t = g == 0xffff ? -1 : group_seq_type(g & 0xff);
    }
    if (nstarts >= 8) return;
    uint32_t cur = ad && t >= 0 && t < 8 ? rds32(ad + 0xe0 + 4 * t) : 0;
    starts[nstarts++] = (Start){ad, cur, dest, c->esp, site, cur ? rds32(cur + 0x44) : 0, dest ? rds32(dest + 0x44) : 0};
}
void fme_knvse_start_after(CPU *c, uint32_t site) {
    if (nstarts <= 0 || starts[nstarts - 1].site != site || starts[nstarts - 1].esp + 12 != c->esp) return;
    Start s = starts[--nstarts];
    fme_knvse_mt_start_after(s.ad);
    if (!s.ad || !s.current || !s.dest || s.current == s.dest) return;
    fix_gait_switch(&s);
    if (!FIX_ON("bFixBlendSamePriority")) return;
    uint32_t idle = rds32(s.ad + 0xe0);
    unsigned g = SEQ_GROUP(s.dest);
    if (!idle || rds32(idle + 0x44) != 1 || g == 0xffff || group_seq_type(g & 0xff) != 4) return;   // idle animating, weapon section
    if (rds32(s.current + 0x44) != 3 || rds32(s.dest + 0x44) != 2 || kf_no_fix(s.dest)) return;   // ease out -> ease in
    fix_same_priority(s.current, s.dest, idle);
}

// bFixEndKeyTimeShorterThanStopTime: a KF exported with its stop time past the last key of every track holds its last
// pose until the stop time, and the game's position and rotation key lookups read past the end of a track's keys for
// times after its last key. As the KF loads: when every track ends before the stop time, the sequence ends where its
// keys end (text keys past it are pulled back to it); a position or rotation track that still ends early gets its last
// key moved to the end. Tracks whose keys can't be read (B-spline, Euler rotations) are left as they are, and the end
// isn't moved for a KF that has them.
// NiTransformInterpolator: the one class whose GetRTTI (vtable +8) is 0xa3fad0; its NiTransformData at +0x2c: counts
// rotation +8, position +0xa (u16), rotation key type +0x10 (4: Euler), key sizes rotation +0x1c, position +0x1d,
// keys rotation +0x20, position +0x24, scale +0x28 (count +0xc, size +0x1e); every key starts with its time.
#define FNV_TRANSFORM_INTERP_RTTI_FN 0x00a3fad0u
static uint32_t transform_data(uint32_t interp) {
    if (interp < 0x10000 || rds32(rds32(interp) + 8) != FNV_TRANSFORM_INTERP_RTTI_FN) return 0;
    uint32_t d = rds32(interp + 0x2c);
    return d >= 0x10000 ? d : 0;
}
static uint32_t last_key(uint32_t d, int which) {   // 0 rotation, 1 position, 2 scale: the last key's address, or 0
    unsigned n = rds16(d + 8 + 2 * which), size = rds8(d + 0x1c + which);
    uint32_t keys = rds32(d + 0x20 + 4 * which);
    if (!n || !size || keys < 0x10000) return 0;
    if (which == 0 && rds32(d + 0x10) == 4) return 0;   // Euler: the times are in its three tracks
    return keys + size * (n - 1);
}
static void fix_end_time(uint32_t seq) {
    if (!FIX_ON("bFixEndKeyTimeShorterThanStopTime")) return;
    uint32_t n = SEQ_NBLOCKS(seq);
    if (n > 1024 || rds32(seq + 0x14) < 0x10000) return;
    float begin = rdsf(seq + 0x2c), end = rdsf(seq + 0x30), data_end = -1e30f;
    int known = 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t interp = rds32(SEQ_BLOCK(seq, i));
        if (!interp) continue;
        uint32_t d = transform_data(interp);
        if (!d) {
            known = 0;
            continue;
        }
        if (rds16(d + 8) && rds32(d + 0x10) == 4) known = 0;
        for (int w = 0; w < 3; w++) {
            uint32_t k = last_key(d, w);
            if (k && rdsf(k) > data_end) data_end = rdsf(k);
        }
    }
    if (known && data_end > begin && data_end < end - 1e-4f) {
        fix_trace("EndKeyTimeShorterThanStopTime", "%s: stop time %.4f, last key %.4f", SEQ_NAME(seq), end, data_end);
        uint32_t arr;
        int nk = kf_keys(seq, &arr);
        for (int i = 0; i < nk; i++) {
            float t = rdsf(arr + 8 * i);
            if (t > data_end && t <= end) wrsf(arr + 8 * i, data_end);
        }
        wrsf(seq + 0x30, data_end);
        end = data_end;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t d = transform_data(rds32(SEQ_BLOCK(seq, i)));
        for (int w = 0; d && w < 2; w++) {
            uint32_t k = last_key(d, w);
            if (k && rdsf(k) < end) wrsf(k, end);
        }
    }
}

// bFixRootMotionAfterMovement: Animation::Update (0x4932c6) drops all root motion while the last walk or run eases out
// with no movement group playing, so a walk fading out alone doesn't slide the actor. That also drops the motion of
// everything else: an attack started from a run loses the start of its lunge. When another animation that is playing
// or easing in moves the root, the last movement sequence is answered as inactive there, so the motion is kept.
// "Moves the root": its Bip01 track gets 16 units or more (on the ground) from where it starts, sampled at 32 times
// with the interpolator's own Update (vtable +0x8c; result {translate, rotate, scale}, translate x -FLT_MAX: none).
// Kept per sequence.
#define NEG_FLT_MAX_BITS 0xff7fffffu
typedef struct {
    uint32_t seq, name;
    float travel;
} RootTravel;
static RootTravel travels[512];
static pthread_mutex_t travel_lock = PTHREAD_MUTEX_INITIALIZER;
static float root_travel(uint32_t ad, uint32_t seq) {
    uint32_t name = rds32(seq + 8), h = (seq >> 4) % 512;
    pthread_mutex_lock(&travel_lock);
    if (travels[h].seq == seq && travels[h].name == name) {
        float t = travels[h].travel;
        pthread_mutex_unlock(&travel_lock);
        return t;
    }
    pthread_mutex_unlock(&travel_lock);
    float travel = 0;
    uint32_t root = rds32(ad + 0xc), block = root >= 0x10000 ? seq_block_named(seq, rds32(root + 8)) : 0;
    uint32_t interp = block ? rds32(block) : 0;
    if (interp >= 0x10000) {
        if (!fx) fx = fme_api();
        uint32_t update = rds32(rds32(interp) + 0x8c), v = gmalloc(0x20);
        float begin = rdsf(seq + 0x2c), end = rdsf(seq + 0x30), sx = 0, sy = 0;
        int have_start = 0;
        for (int i = 0; i <= 32 && v; i++) {
            float t = begin + (end - begin) * (float)i / 32.0f;
            uint32_t tb;
            memcpy(&tb, &t, 4);
            wrs32(v, NEG_FLT_MAX_BITS);
            uint32_t a[3] = {tb, root, v};
            if (!(fx->call_this(update, interp, 3, a) & 0xff) || rds32(v) == NEG_FLT_MAX_BITS) continue;
            float x = rdsf(v), y = rdsf(v + 4);
            if (!have_start) {
                sx = x, sy = y, have_start = 1;
                continue;
            }
            float d = hypotf(x - sx, y - sy);
            if (d > travel) travel = d;
        }
        if (v) gfree(v);
        wrs32(interp + 8, NEG_FLT_MAX_BITS);   // its cached last time: shared by every copy of the KF
    }
    pthread_mutex_lock(&travel_lock);
    travels[h] = (RootTravel){seq, name, travel};
    pthread_mutex_unlock(&travel_lock);
    return travel;
}
uint32_t fme_knvse_fix_root_motion(CPU *c, uint32_t ad, uint32_t state) {
    (void)c;
    if (!state || !ad || !FIX_ON("bFixRootMotionAfterMovement")) return state;
    for (int i = 0; i < 8; i++) {
        uint32_t s = rds32(ad + 0xe0 + 4 * i), st = s ? rds32(s + 0x44) : 0;
        if (!s || (st != 1 && st != 2 && st != 5)) continue;   // animating, easing in, a transition's destination
        unsigned g = SEQ_GROUP(s);
        if (g == 0xffff || group_seq_type(g & 0xff) == 1) continue;   // not the movement section
        float tr = root_travel(ad, s);
        if (tr >= 16) {
            static int n;
            if (n++ < 10) fix_trace("RootMotionAfterMovement", "%s moves the root %.0f: motion kept", SEQ_NAME(s), tr);
            return 0;
        }
    }
    return state;
}

// bFixAccumRootBlend: Gamebryo's NiBlendAccumTransformInterpolator (the actor's root motion) drops a frame of motion
// when a second animation joins a single one or one of two leaves, so the actor stutters at those switches. As
// Gamebryo 2.3 does it: when one joins, the one playing keeps its last value, with the frame its deltas are measured in
// set from the accumulated transform; when one leaves, the one left carries on from its last value, which the
// accumulated transform takes out of itself; and an animation's first update gives no delta (invalid) instead of a
// zero one, which counted at its weight and slowed the actor.
// Layout: NiBlendInterpolator (array size +0xd, count +0xe, single index +0xf, items at +0x14, 0x18 each), then the
// accumulated transform +0x30 (0x20: translate, rotate w x y z, scale; -FLT_MAX in a part's first float: none), the
// accum items +0x50 {last time +0, last value +4, delta +0x24, reference frame 3x3 +0x44} (0x68 each), reset +0x54.
// AddInterpInfo (0xa392b0, 4 arguments) and RemoveInterpInfo (0xa393c0, 1) are its own (its vtable's only entries
// for them); the hooks run them and then adjust. HierApply (0xa38830) and HierInvert (0xa386a0) are the game's.
#define ACC_ADD 0x00a392b0u
#define ACC_REMOVE 0x00a393c0u
#define QT_HIER_APPLY 0x00a38830u
#define QT_HIER_INVERT 0x00a386a0u
#define ACC_ITEM(b, i) (rds32((b) + 0x50) + 0x68u * (i))
static int qt_part_valid(uint32_t qt, int part) {   // 0 translate, 1 rotate, 2 scale
    static const uint32_t at[3] = {0, 0x10, 0x1c};   // translate x, rotate x, scale
    return rds32(qt + at[part]) != NEG_FLT_MAX_BITS;
}
static int qt_invalid(uint32_t qt) {
    return !qt_part_valid(qt, 0) && !qt_part_valid(qt, 1) && !qt_part_valid(qt, 2);
}
static __thread int acc_inside;
typedef struct {
    uint32_t w[0x24 / 4];   // last time + last value
} AccLast;
static void acc_save(uint32_t item, AccLast *s) {
    for (int k = 0; k < 9; k++) s->w[k] = rds32(item + 4 * k);
}
static void acc_restore(uint32_t item, const AccLast *s) {
    for (int k = 0; k < 9; k++) wrs32(item + 4 * k, s->w[k]);
}
int fme_knvse_accum_add(CPU *c, uint32_t blend, uint32_t *ret) {
    if (acc_inside || !FIX_ON("bFixAccumRootBlend")) return 0;
    if (!fx) fx = fme_api();
    unsigned single = rds8(blend + 0xf);
    int have = 0;
    AccLast saved;
    if (rds8(blend + 0xe) == 1 && single != 0xff && rds32(blend + 0x50) >= 0x10000 && !qt_invalid(blend + 0x30) &&
        !qt_invalid(ACC_ITEM(blend, single) + 4)) {
        acc_save(ACC_ITEM(blend, single), &saved);
        have = 1;
    }
    uint32_t a[4] = {rds32(c->esp + 4), rds32(c->esp + 8), rds32(c->esp + 12), rds32(c->esp + 16)};
    acc_inside = 1;
    uint32_t r = fx->call_this(ACC_ADD, blend, 4, a);
    acc_inside = 0;
    *ret = r;
    if (have && (r & 0xff) != 0xff && rds8(blend + 0xe) == 2) {
        uint32_t item = ACC_ITEM(blend, single);
        acc_restore(item, &saved);
        // the reference frame: accumulated rotation times the inverse of the last one (identity where one is missing)
        float aw = 1, ax = 0, ay = 0, az = 0, lw = 1, lx = 0, ly = 0, lz = 0;
        if (qt_part_valid(blend + 0x30, 1))
            aw = rdsf(blend + 0x3c), ax = rdsf(blend + 0x40), ay = rdsf(blend + 0x44), az = rdsf(blend + 0x48);
        if (qt_part_valid(item + 4, 1)) {
            float w = rdsf(item + 0x10), x = rdsf(item + 0x14), y = rdsf(item + 0x18), z = rdsf(item + 0x1c);
            float n = w * w + x * x + y * y + z * z;
            if (n > 1e-12f) lw = w / n, lx = -x / n, ly = -y / n, lz = -z / n;
        }
        float w = aw * lw - ax * lx - ay * ly - az * lz, x = aw * lx + ax * lw + ay * lz - az * ly;
        float y = aw * ly - ax * lz + ay * lw + az * lx, z = aw * lz + ax * ly - ay * lx + az * lw;
        float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y),
                      2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
                      2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)};
        for (int k = 0; k < 9; k++) wrsf(item + 0x44 + 4 * k, m[k]);
        static int n;
        if (n++ < 5) fix_trace("AccumRootBlend", "%08X: second animation joined, the playing one keeps its last value (t %.3f)", blend, rdsf(item));
    }
    return 1;
}
int fme_knvse_accum_remove(CPU *c, uint32_t blend) {
    if (acc_inside || !FIX_ON("bFixAccumRootBlend")) return 0;
    if (!fx) fx = fme_api();
    unsigned index = rds32(c->esp + 4) & 0xff, size = rds8(blend + 0xd), left = 0xff;
    int have = 0;
    AccLast saved;
    if (rds8(blend + 0xe) == 2 && rds32(blend + 0x50) >= 0x10000 && !qt_invalid(blend + 0x30)) {
        for (unsigned i = 0; i < size && left == 0xff; i++)
            if (i != index && rds32(rds32(blend + 0x14) + 0x18 * i)) left = i;
        if (left != 0xff && !qt_invalid(ACC_ITEM(blend, left) + 4)) {
            acc_save(ACC_ITEM(blend, left), &saved);
            have = 1;
        }
    }
    uint32_t a[1] = {index};
    acc_inside = 1;
    fx->call_this(ACC_REMOVE, blend, 1, a);
    acc_inside = 0;
    if (have && rds8(blend + 0xe) == 1 && rds8(blend + 0xf) == left && rds8(blend + 0x54)) {
        uint32_t item = ACC_ITEM(blend, left), buf = gmalloc(0x60);
        acc_restore(item, &saved);
        if (buf) {   // accumulated = accumulated.HierApply(last.HierInvert())
            for (int k = 0; k < 8; k++) wrs32(buf + 4 * k, saved.w[1 + k]);
            uint32_t inv = buf + 0x20, out = buf + 0x40;
            fx->call_this(QT_HIER_INVERT, buf, 1, &inv);
            uint32_t ha[2] = {out, inv};
            fx->call_this(QT_HIER_APPLY, blend + 0x30, 2, ha);
            for (int k = 0; k < 8; k++) wrs32(blend + 0x30 + 4 * k, rds32(out + 4 * k));
            gfree(buf);
        }
        wrs8(blend + 0x54, 0);
        static int n;
        if (n++ < 5) fix_trace("AccumRootBlend", "%08X: one of two left, the other carries on from its last value", blend);
    }
    return 1;
}
// CalculateValue in UpdateTransform (0xa3a627, index on the stack, blend in esi): its first update's delta made invalid
static __thread uint32_t calc_blend, calc_index;
static __thread int calc_first;
void fme_knvse_accum_calc_before(CPU *c, uint32_t blend) {
    calc_blend = blend, calc_index = rds32(c->esp) & 0xff;
    calc_first = blend && FIX_ON("bFixAccumRootBlend") && rds32(blend + 0x50) >= 0x10000 &&
                 rds32(ACC_ITEM(blend, calc_index)) == NEG_FLT_MAX_BITS;
}
void fme_knvse_accum_calc_after(uint32_t blend) {
    if (!calc_first || blend != calc_blend) return;
    calc_first = 0;
    uint32_t delta = ACC_ITEM(blend, calc_index) + 0x24;
    for (int k = 0; k < 8; k++) wrs32(delta + 4 * k, NEG_FLT_MAX_BITS);   // translate, rotate, scale: all none
}

// ---- bFixWeaponStance / bFixAttackISTransition: the player's weapon animation moved to another variant of itself while
// it plays. The game picks an attack's or reload's stance (standing, sneaking) and its aim (hip, iron sights) once, as
// it starts, and keeps it to the end, so crouching mid-reload or raising the sights mid-shot leaves the arms in the old
// pose. Here the playing sequence cross-fades to the variant at the same point of its length, and the anim data and
// process are told the variant plays, so the rest of the action (its hit, eject and end keys) runs from it.
#define FNV_NEAREST_GROUP 0x00495740u    // AnimData::GetNearestGroupID(group, no recursion) (thiscall)
#define FNV_SET_ACTION_SEQ 0x008a73e0u   // Actor::SetAnimActionAndSequence(action, sequence) (thiscall)
#define FNV_DEFAULT_BLEND 0x011c56fcu    // the default blend setting; its value at +4
#define SEQ_STATE(s) rds32((s) + 0x44)
#define AD_SEQ(ad, i) rds32((ad) + 0xe0 + 4u * (unsigned)(i))
#define MOVE_BITS 0x7000u
typedef struct {
    uint32_t ad, seq, src;
    float from;   // the game time the source's own ease-in would have ended; then the variant counts as playing
} Variant;
static Variant variants[16];
static int nvariants;
static pthread_mutex_t variant_lock = PTHREAD_MUTEX_INITIALIZER;

static float group_blend_in(uint32_t seq) {   // TESAnimGroup: blend +0x29, blend in +0x2a, in frames of 1/30 s
    uint32_t g = seq_anim_group(seq);
    unsigned f = g >= 0x10000 ? (rds8(g + 0x2a) ? rds8(g + 0x2a) : rds8(g + 0x29)) : 0;
    return f ? f / 30.0f : rdsf(FNV_DEFAULT_BLEND + 4);
}
// the sequence the anim data would play for a group: an override first, else the game's own from the group map
static uint32_t group_sequence(uint32_t ad, unsigned gid) {
    Choice ch;
    pthread_mutex_lock(&reg_lock);
    int found = nentries && choose(ad, (int)gid, NULL, &ch);
    pthread_mutex_unlock(&reg_lock);
    if (found) return actor_sequence(ad, ch.path);
    uint32_t out = gcalloc(1, 4), k[2] = {gid, out}, s = 0;
    if (fx->call_this(FNV_MAP_LOOKUP, AD_MAP(ad), 2, k) & 0xff) {
        uint32_t base = rds32(out), ia[1] = {0xffffffffu};
        if (base) s = fx->call_this(rds32(rds32(base) + 0x10), base, 1, ia);   // a multiple: one of them
    }
    gfree(out);
    return s;
}
static unsigned nearest_group(uint32_t ad, unsigned gid) {
    uint32_t a[2] = {gid, 0};
    return fx->call_this(FNV_NEAREST_GROUP, ad, 2, a) & 0xffff;
}
// the cross-fade: slot's playing sequence to target, at the same proportion of its length
static int to_variant(uint32_t ad, uint32_t target, int slot, float blend) {
    uint32_t src = AD_SEQ(ad, slot), st = src ? SEQ_STATE(src) : 0;
    if (!src || !target || src == target || (st != 1 && st != 2) || SEQ_STATE(target) != 0) return 0;
    float t = rdsf(ad + 0xd0), end_s = rdsf(src + 0x30), end_t = rdsf(target + 0x30), freq = rdsf(target + 0x28);
    float frame = end_s > 0 ? rdsf(src + 0x3c) / end_s * end_t : 0, from = -1e30f;
    if (st == 2) from = rds32(src + 0x4c) == NEG_FLT_MAX_BITS ? t + rdsf(src + 0x50) : rdsf(src + 0x50);
    uint32_t q[7] = {src, target, fbits(blend), 0, 1, fbits(rdsf(src + 0x1c)), 0};
    if (!(fx->call_this(FNV_MGR_CROSSFADE, AD_MGR(ad), 7, q) & 0xff)) return 0;
    wrsf(target + 0x48, (freq > 0 ? frame / freq : frame) - t);
    unsigned g = SEQ_GROUP(target);
    wrs32(ad + 0xe0 + 4u * (unsigned)slot, target);
    if (g != 0xffff) wrs16(ad + 0x4c + 2u * (unsigned)slot, (uint16_t)g);
    uint32_t actor = AD_ACTOR(ad), proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    if (slot >= 4 && slot <= 6 && proc && rds32(proc + 0x28) == 0 && !ad_is_1st(ad) &&
        rds32(proc + 0x1c4 + 4u * (unsigned)(slot - 4)) == src)
        wrs32(proc + 0x1c4 + 4u * (unsigned)(slot - 4), target);
    pthread_mutex_lock(&variant_lock);
    int i;
    for (i = 0; i < nvariants && variants[i].ad != ad; i++) {}
    if (i == nvariants || variants[i].seq != src) {   // a variant of a variant keeps the first one's time
        if (i == nvariants && nvariants < 16) nvariants++;
        if (i < 16) variants[i] = (Variant){ad, target, src, from};
    } else
        variants[i].seq = target, variants[i].src = src;
    pthread_mutex_unlock(&variant_lock);
    return 1;
}
// the hooks after the anim data's GetState tests (0x491b20 and 0x491c78 in its update, 0x494bed and 0x494c0e when a
// sequence's keys run): a variant that came in mid-ease-in counts as playing when its source would have, so the action's
// keys come when they would have without the switch. The source, fading out, keeps time with it.
uint32_t fme_knvse_variant_state(uint32_t seq, uint32_t state) {
    state = fme_knvse_mt_root_state(seq, state);   // a start or stop clip's section clock runs while it eases in
    if (!nvariants || !seq) return state;
    uint32_t r = state;
    pthread_mutex_lock(&variant_lock);
    for (int i = 0; i < nvariants; i++) {
        Variant *v = &variants[i];
        if (AD_SEQ(v->ad, 4) != v->seq && AD_SEQ(v->ad, 5) != v->seq && AD_SEQ(v->ad, 6) != v->seq) {
            variants[i--] = variants[--nvariants];   // it no longer plays
            continue;
        }
        if (v->seq != seq) continue;
        float t = rdsf(v->ad + 0xd0);
        if (state == 2 && t >= v->from) r = 1;
        uint32_t src = v->src;
        float end_t = rdsf(seq + 0x30), end_s = rdsf(src + 0x30), fs = rdsf(src + 0x28);
        if (SEQ_STATE(src) == 3 && end_t > 0 && fs > 0) {
            float p = rdsf(seq + 0x3c) / end_t;
            wrsf(src + 0x48, p * end_s / fs - t);
        }
    }
    pthread_mutex_unlock(&variant_lock);
    return r;
}
static void set_action_seq(uint32_t actor, uint32_t src3, uint32_t target3) {
    uint32_t proc = rds32(actor + 0x68);
    if (!proc || fx->call_this(rds32(rds32(proc) + 0x3e8), proc, 0, NULL) != src3) return;
    uint32_t a[2] = {fx->call_this(rds32(rds32(proc) + 0x3e4), proc, 0, NULL) & 0xffff, target3};
    fx->call_this(FNV_SET_ACTION_SEQ, actor, 2, a);
}
// the weapon sequences (weapon, up, down) of one anim data moved from groups g to want: 1 if the weapon one moved
static int weapon_to_variants(uint32_t ad, unsigned g, unsigned want, float blend, int nearest) {
    if (!ad) return 0;
    unsigned v = nearest ? nearest_group(ad, want) : want;
    if (v == 0xffff || v == g || (nearest && (v & ~MOVE_BITS) != (g & ~MOVE_BITS))) return 0;
    if (!to_variant(ad, group_sequence(ad, v), 4, blend)) return 0;
    for (unsigned k = 1; k <= 2; k++) {
        uint32_t s = AD_SEQ(ad, 4 + k);
        if (s && SEQ_GROUP(s) == g + k) to_variant(ad, group_sequence(ad, v + k), 4 + (int)k, blend);
    }
    return 1;
}
static void fix_weapon_stance(uint32_t pl, uint32_t ad3) {
    uint32_t seq = AD_SEQ(ad3, 4);
    unsigned g = seq ? SEQ_GROUP(seq) : 0xffff;
    if (g == 0xffff || !strncasecmp(group_names[g & 0xff], "Aim", 3) || SEQ_STATE(seq) == 0) return;
    uint32_t q[4] = {g & 0xff, weapon_info(pl), 0, ad3};
    unsigned bits = fx->call_this(FNV_ANIM_ACTOR_GROUP, pl, 4, q) & MOVE_BITS;
    if ((g & MOVE_BITS) == bits) return;
    float blend = -1;
    for (int s = 1; s >= 0 && blend < 0; s--) {   // the body's own move to the stance: end together with it
        uint32_t b = AD_SEQ(ad3, s);
        if (b && SEQ_STATE(b) == 2) {
            float end = rdsf(b + 0x50);
            blend = rds32(b + 0x4c) == NEG_FLT_MAX_BITS ? end : end - rdsf(ad3 + 0xd0);
        }
    }
    unsigned want = (g & ~MOVE_BITS) | bits;
    uint32_t target_probe = group_sequence(ad3, nearest_group(ad3, want));
    if (blend <= 0) blend = group_blend_in(target_probe);
    if (!weapon_to_variants(ad3, g, want, blend, 1)) return;
    static int n;
    if (n++ < 20) fix_trace("WeaponStance", "%s -> %s (%.2fs)", SEQ_NAME(seq), SEQ_NAME(AD_SEQ(ad3, 4)), blend);
    uint32_t ad1 = anim_data_1st(), s1 = ad1 ? AD_SEQ(ad1, 4) : 0;
    if (s1 && SEQ_GROUP(s1) != 0xffff) weapon_to_variants(ad1, SEQ_GROUP(s1), (SEQ_GROUP(s1) & ~MOVE_BITS) | bits, blend, 1);
    set_action_seq(pl, seq, AD_SEQ(ad3, 4));
}
static void fix_attack_is(uint32_t pl, uint32_t ad3) {
    static int aim = -2, aim_is;
    if (aim == -2) groups_init(), aim = group_named("Aim"), aim_is = group_named("AimIS");
    uint32_t proc = rds32(pl + 0x68), seq = AD_SEQ(ad3, 4);
    unsigned g = seq ? SEQ_GROUP(seq) : 0xffff;
    if (!proc || g == 0xffff || rds32(ad3 + 0x5c + 4 * 4) < 1) return;
    unsigned b = g & 0xff;
    const char *n = group_names[b];
    if (!*n || !strncasecmp(n, "Aim", 3)) return;
    char with[48];
    int to_is;
    snprintf(with, sizeof with, "%sIS", n);
    if (b + 3 < NGROUPS && !strcasecmp(group_names[b + 3], with)) to_is = 1;
    else if (b >= 3 && (snprintf(with, sizeof with, "%sIS", group_names[b - 3]), !strcasecmp(n, with))) to_is = 0;
    else return;
    if ((rds8(proc + 0x228) != 0) != to_is) return;   // aiming now as the attack already is
    unsigned want = to_is ? g + 3 : g - 3;
    int ag = to_is ? aim_is : aim;
    float blend = ag >= 0 ? group_blend_in(group_sequence(ad3, (g & ~0xffu) | (unsigned)ag)) : 0.2f;
    if (!weapon_to_variants(ad3, g, want, blend, 0)) return;
    static int cnt;
    if (cnt++ < 20) fix_trace("AttackISTransition", "%s -> %s (%.2fs)", SEQ_NAME(seq), SEQ_NAME(AD_SEQ(ad3, 4)), blend);
    uint32_t ad1 = anim_data_1st(), s1 = ad1 ? AD_SEQ(ad1, 4) : 0;
    unsigned g1 = s1 ? SEQ_GROUP(s1) : 0xffff;
    if (g1 != 0xffff && (g1 & 0xff) == b) weapon_to_variants(ad1, g1, to_is ? g1 + 3 : g1 - 3, blend, 0);
    set_action_seq(pl, seq, AD_SEQ(ad3, 4));
}
// once a frame, outside menus
static void aim_transitions_frame(uint32_t pl);
static void respect_end_key_frame(uint32_t pl);
static void jam_frame(void);
static void fixes_frame(void) {
    uint32_t pl = player(), im = rds32(0x011d8a80u);
    if (!pl || (im && rds8(im + 0xc) == 2)) return;
    aim_transitions_frame(pl);
    respect_end_key_frame(pl);
    jam_frame();
    int stance = FIX_ON("bFixWeaponStance"), is = FIX_ON("bFixAttackISTransition");
    if (!stance && !is) return;
    uint32_t ad3 = anim_data_3rd(pl);
    if (!ad3) return;
    groups_init();
    if (stance) fix_weapon_stance(pl, ad3);
    if (is) fix_attack_is(pl, ad3);
}

// ---- bBlendSmoothing / fBlendSmoothness: a bone's pose made from several animations is a weighted sum. Its weights
// (the "normalized weights" of the bone's NiBlendTransformInterpolator) jump whenever animations are added or dropped at
// once (a jump loop switched to its landing, an attack cut off by a reload, a sequence stopped in the middle of its
// ease-out), and then the bone snaps. Here each bone's weights are followed from one update to the next: a jump becomes
// an offset that dies away over FADE seconds, so the pose left behind fades instead. An animation the game takes out of
// a blend while it still shows stays there at no weight until it has faded, and leaves then. fBlendSmoothness (0..1)
// also slows that share of every blend in progress. Animations with a noBlendSmoothing or noBlend text key aren't
// smoothed. Our own design: the per-bone state is kept in a table here, not on the bones.
#define BLEND_XFORM_VTBL 0x0109750cu   // NiBlendTransformInterpolator
#define BL_ITEMS(b) rds32((b) + 0x14)  // {interp, weight, normalized weight, priority +0xc, ease spinner +0x10, time}
#define BL_ITEM(b, i) (BL_ITEMS(b) + 0x18u * (unsigned)(i))
#define BL_SIZE(b) rds8((b) + 0xd)
#define BL_COUNT(b) rds8((b) + 0xe)
#define PRIO_NONE 0x80u                // Gamebryo's invalid priority: what a fading item is given
#define FADE 0.075f                    // seconds for an absorbed jump to die away (to about a third)
#define MAX_BITEMS 8
typedef struct {
    uint32_t interp;
    float calc, smooth, offset;   // computed and blended weights last time (calc < 0: not blended), offset absorbing jumps
    float w, spin;                // the item's own weight and ease spinner last time (w < 0: none)
    float since;                  // fading since this time (< 0: not fading)
    float faded;                  // elapsed fading time (also advances when a menu passes a constant time)
} BItem;
typedef struct {
    uint32_t blend, sig, frame, smooth_frame;
    float time;
    int n;
    BItem it[MAX_BITEMS];
} BRec;
#define NBREC 32768u
static BRec *brecs;
static pthread_mutex_t brec_locks[64];
static pthread_once_t brec_once = PTHREAD_ONCE_INIT;
static void brec_init(void) {
    brecs = calloc(NBREC, sizeof *brecs);
    for (int i = 0; i < 64; i++) pthread_mutex_init(&brec_locks[i], NULL);
}
static unsigned brec_slot(uint32_t b) {
    return ((b >> 4) * 0x9e3779b1u) >> 17;   // 15 bits
}
// the record for a blend, made if asked (an old one taken over); the lock of its stripe held on return when found
static BRec *brec_get(uint32_t b, int make, pthread_mutex_t **lk) {
    pthread_once(&brec_once, brec_init);
    if (!brecs) return NULL;
    unsigned s = brec_slot(b);
    *lk = &brec_locks[(s >> 2) & 63];
    pthread_mutex_lock(*lk);
    for (unsigned k = 0; k < 4; k++) {   // the four slots of a probe share a stripe: same s & ~3
        BRec *r = &brecs[(s & ~3u) | k];
        if (r->blend == b) return r->frame = blend_frame, r;
    }
    if (make) {
        BRec *old = NULL;
        for (unsigned k = 0; k < 4; k++) {
            BRec *r = &brecs[(s & ~3u) | k];
            if (!old || r->frame < old->frame) old = r;
        }
        if (old->blend) __atomic_add_fetch(&blend_evicts, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&blend_makes, 1, __ATOMIC_RELAXED);
        memset(old, 0, sizeof *old);
        old->blend = b, old->frame = blend_frame, old->time = -1;
        return old;
    }
    pthread_mutex_unlock(*lk);
    return NULL;
}
static int blend_on(void) {
    return FIX_ON("bBlendSmoothing");
}
static int is_xform_blend(uint32_t b) {
    return b >= 0x10000 && rds32(b) == BLEND_XFORM_VTBL && BL_ITEMS(b) >= 0x10000;
}
static int item_fading(uint32_t it) {
    return rds8(it + 0xc) == PRIO_NONE && rdsf(it + 4) == 0;
}
static void compute_highs(uint32_t b) {   // the two highest priorities among the items still in use
    int hi = -128, next = -128;
    for (unsigned i = 0; i < BL_SIZE(b); i++) {
        uint32_t it = BL_ITEM(b, i);
        int p = (int8_t)rds8(it + 0xc);
        if (!rds32(it) || p == -128) continue;
        if (p > hi) next = hi, hi = p;
        else if (p < hi && p > next) next = p;
    }
    wrs8(b + 0x10, (uint8_t)hi);
    wrs8(b + 0x11, (uint8_t)next);
}
static void blend_remove(uint32_t b, unsigned i) {   // the game's RemoveInterpInfo (virtual +0xe0)
    uint32_t a[1] = {i};
    fx->call_this(rds32(rds32(b) + 0xe0), b, 1, a);
}
// sequences with noBlendSmoothing / noBlend: the interpolators they attach, which then turn smoothing off for the bone
static uint32_t noblend_interps[1024];
static int noblend_n;
static pthread_mutex_t noblend_lock = PTHREAD_MUTEX_INITIALIZER;
static int seq_noblend(uint32_t seq) {
    uint32_t arr;
    int n = seq >= 0x10000 ? kf_keys(seq, &arr) : 0;
    for (int i = 0; i < n; i++) {
        const char *t = gp(rds32(arr + 8 * i + 4));
        if (t && (strcasestr(t, "noBlendSmoothing") || strcasestr(t, "noBlend"))) return 1;
    }
    return 0;
}
static int interp_noblend(uint32_t interp) {
    if (!noblend_n) return 0;
    int r = 0;
    pthread_mutex_lock(&noblend_lock);
    for (int i = 0; i < noblend_n && !r; i++) r = noblend_interps[i] == interp;
    pthread_mutex_unlock(&noblend_lock);
    return r;
}
// the sequence each interpolator was last attached for (AttachInterpolators), for bFixOverlappingBlends
#define NSEQMAP 65536u
static uint32_t (*seq_map)[2];
static pthread_mutex_t seq_map_lock = PTHREAD_MUTEX_INITIALIZER;
static void seq_map_set(uint32_t interp, uint32_t seq) {
    pthread_mutex_lock(&seq_map_lock);
    if (!seq_map) seq_map = calloc(NSEQMAP, sizeof *seq_map);
    if (seq_map) {
        unsigned h = ((interp >> 3) * 0x9e3779b1u) >> 16, k;
        for (k = 0; k < 8 && seq_map[(h + k) % NSEQMAP][0] && seq_map[(h + k) % NSEQMAP][0] != interp; k++) {}
        if (k == 8) k = 0;   // full here: the first one goes
        seq_map[(h + k) % NSEQMAP][0] = interp, seq_map[(h + k) % NSEQMAP][1] = seq;
    }
    pthread_mutex_unlock(&seq_map_lock);
}
static uint32_t seq_map_get(uint32_t interp) {
    uint32_t r = 0;
    pthread_mutex_lock(&seq_map_lock);
    if (seq_map) {
        unsigned h = ((interp >> 3) * 0x9e3779b1u) >> 16;
        for (unsigned k = 0; k < 8 && !r; k++)
            if (seq_map[(h + k) % NSEQMAP][0] == interp) r = seq_map[(h + k) % NSEQMAP][1];
    }
    pthread_mutex_unlock(&seq_map_lock);
    return r;
}
// NiControllerSequence's destructor (0xa35640, entry; BSAnimGroupSequence's runs it too): its interpolators can outlive
// it (one still fading in a blend holds a reference), so their entries go with it, or seq_map_get would give a freed
// sequence whose +0x74 is whatever the memory holds now.
void fme_knvse_seq_destroy(uint32_t seq) {
    if (!seq) return;
    pthread_mutex_lock(&seq_map_lock);
    if (seq_map) {
        uint32_t n = SEQ_NBLOCKS(seq), arr = rds32(seq + 0x14);
        for (uint32_t i = 0; arr && i < n; i++) {
            uint32_t interp = rds32(arr + 0x10u * i);
            if (!interp) continue;
            unsigned h = ((interp >> 3) * 0x9e3779b1u) >> 16;
            for (unsigned k = 0; k < 8; k++) {
                uint32_t *e = seq_map[(h + k) % NSEQMAP];
                if (e[0] == interp && e[1] == seq) e[0] = e[1] = 0;
            }
        }
    }
    pthread_mutex_unlock(&seq_map_lock);
}
static int seq_is_blend_actor(uint32_t seq) {
    if (!seq || seq < 0x10000) return 0;
    if (rds32(seq) == BS_ANIM_GROUP_SEQ_VTBL) return 1;
    const char *name = SEQ_NAME(seq);
    return name && strcmp(name, "__TempBlendSequence__") == 0;
}
static int blend_is_actor(uint32_t b) {
    for (unsigned i = 0; i < BL_SIZE(b); i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        if (!interp || item_fading(it)) continue;
        uint32_t seq = seq_map_get(interp);
        if (seq && seq_is_blend_actor(seq)) return 1;
    }
    return 0;
}
// bFixOverlappingBlends (with blend smoothing): Gamebryo blends only a bone's two highest priorities, so when two
// switches between animations overlap on a bone (the weapon section cross-fading while the body's does), the weights
// swing between them far from what either switch alone would give. Here each switch (the sequences of one manager whose
// ease began at the same time) is taken as a choice between its two ends, made with the share its own blend has
// reached; each combination of ends blends as the game would blend animations that aren't easing (the highest priority,
// by weight), and the bone gets the mix of all combinations. Our own formulation of what kNVSE's fix aims at.
typedef struct {
    uint32_t owner, start;
    float from, to;
    int pfrom, pto, has_from, has_to, relevant;
    unsigned bit;
    float progress;
} Switch;
static float ease_share(float s) {   // the higher priority's share easing in over a lower one at full weight
    float d = s * s + 1 - s;
    return d > 0 ? s * s / d : 0;
}
static int overlap_weights(uint32_t b, const uint32_t *at, int n) {
    if (!FIX_ON("bFixOverlappingBlends") || n < 3) return 0;
    int easing = 0;
    for (int i = 0; i < n; i++)
        if (!item_fading(at[i]) && rdsf(at[i] + 4) > 0 && rdsf(at[i] + 0x10) < 1) easing++;
    if (easing < 2) return 0;
    int role[MAX_BITEMS], sw[MAX_BITEMS], nsw = 0, steady = 0, steady_p = 0;   // role: 0 none, 1 steady, 2 from, 3 to
    Switch S[MAX_BITEMS];
    for (int i = 0; i < n; i++) {
        uint32_t it = at[i], interp = rds32(it);
        role[i] = 0, sw[i] = -1;
        if (item_fading(it)) continue;
        int p = (int8_t)rds8(it + 0xc);
        uint32_t seq = seq_map_get(interp);
        if (!seq) return 0;
        uint32_t st = SEQ_STATE(seq);
        if (st != 2 && st != 3) {
            role[i] = 1;
            if (rdsf(it + 4) > 0 && (!steady || p > steady_p)) steady = 1, steady_p = p;
            continue;
        }
        uint32_t owner = rds32(seq + 0x40), start = rds32(seq + 0x4c);
        if (start == NEG_FLT_MAX_BITS) return 0;   // not yet under way
        int k;
        for (k = 0; k < nsw && !(S[k].owner == owner && S[k].start == start); k++) {}
        if (k == nsw) memset(&S[nsw], 0, sizeof S[0]), S[nsw].owner = owner, S[nsw].start = start, nsw++;
        int to = st == 2;
        role[i] = to ? 3 : 2, sw[i] = k;
        float spin = rdsf(it + 0x10);
        if (to) {
            if (!S[k].has_to || spin > S[k].to) S[k].to = spin;
            if (!S[k].has_to || p > S[k].pto) S[k].pto = p;
            S[k].has_to = 1;
        } else {
            if (!S[k].has_from || spin > S[k].from) S[k].from = spin;
            if (!S[k].has_from || p > S[k].pfrom) S[k].pfrom = p;
            S[k].has_from = 1;
        }
    }
    for (int i = 0; i < n; i++)   // a switch below the highest animation that isn't easing never shows
        if (sw[i] >= 0 && rdsf(at[i] + 4) > 0 && (!steady || (int8_t)rds8(at[i] + 0xc) >= steady_p)) S[sw[i]].relevant = 1;
    int nrel = 0;
    for (int k = 0; k < nsw; k++) {
        if (!S[k].relevant) continue;
        if (nrel == 4) return 0;
        S[k].bit = 1u << nrel++;
        Switch *x = &S[k];
        if (x->has_from && x->has_to && x->pfrom == x->pto) x->progress = x->from + x->to > 0 ? x->to / (x->from + x->to) : 0;
        else if (!x->has_from) x->progress = ease_share(x->to);
        else if (!x->has_to) x->progress = 1 - ease_share(x->from);
        else {
            float hi = x->pto > x->pfrom ? x->to : x->from, lo = x->pto > x->pfrom ? x->from : x->to;
            float sh = hi * hi + lo * lo > 0 ? hi * hi / (hi * hi + lo * lo) : 0;
            x->progress = x->pto > x->pfrom ? sh : 1 - sh;
        }
    }
    if (nrel < 2) return 0;
    float w[MAX_BITEMS] = {0}, total = 0;
    for (unsigned ends = 0; ends < (1u << nrel); ends++) {
        float share = 1;
        for (int k = 0; k < nsw; k++)
            if (S[k].relevant) share *= (ends & S[k].bit) ? S[k].progress : 1 - S[k].progress;
        if (share <= 0) continue;
        int present[MAX_BITEMS], any = 0, top = 0;
        for (int i = 0; i < n; i++) {
            present[i] = rdsf(at[i] + 4) > 0 &&
                         (role[i] == 1 || (role[i] >= 2 && S[sw[i]].relevant && (role[i] == 3) == ((ends & S[sw[i]].bit) != 0)));
            int p = (int8_t)rds8(at[i] + 0xc);
            if (present[i] && (!any || p > top)) top = p, any = 1;
        }
        if (!any) continue;
        float sum = 0;
        for (int i = 0; i < n; i++)
            if (present[i] && (int8_t)rds8(at[i] + 0xc) == top) sum += rdsf(at[i] + 4);
        if (sum <= 0) continue;
        for (int i = 0; i < n; i++)
            if (present[i] && (int8_t)rds8(at[i] + 0xc) == top) w[i] += share * rdsf(at[i] + 4) / sum;
        total += share;
    }
    if (total <= 0) return 0;
    for (int i = 0; i < n; i++) wrsf(at[i] + 8, w[i] / total);
    static int cnt;
    if (cnt++ < 10) fix_trace("OverlappingBlends", "blend %08X: %d switches over %d items", b, nrel, n);
    return 1;
}
// NiControllerSequence::AttachInterpolators, before each AddInterpInfo (0xa30948): an interpolator still fading in this
// blend from an earlier detach leaves it first, so it isn't in it twice. Its smoothing state stays.
void fme_knvse_blend_attach(uint32_t b, uint32_t interp, uint32_t seq) {
    if (!is_xform_blend(b) || !interp) return;
    if (!fx) fx = fme_api();
    if (seq) seq_map_set(interp, seq);
    for (unsigned i = 0; i < BL_SIZE(b); i++) {
        uint32_t it = BL_ITEM(b, i);
        if (rds32(it) == interp && item_fading(it)) {
            blend_remove(b, i);
            __atomic_add_fetch(&blend_stats[1], 1, __ATOMIC_RELAXED);
            break;
        }
    }
    if (blend_on() && seq_noblend(seq)) {
        pthread_mutex_lock(&noblend_lock);
        int k;
        for (k = 0; k < noblend_n && noblend_interps[k] != interp; k++) {}
        if (k == noblend_n) {
            if (noblend_n == 1024) noblend_n = 0;
            noblend_interps[noblend_n++] = interp;
        }
        pthread_mutex_unlock(&noblend_lock);
    }
}
// NiControllerSequence::DetachInterpolators, before each RemoveInterpInfo (0xa30562): an item that still shows stays,
// at no weight and below every priority, and fades. 1: the removal is skipped.
int fme_knvse_blend_detach(uint32_t b, uint32_t idx) {
    idx &= 0xff;
    if (!is_xform_blend(b) || idx >= BL_SIZE(b) || !blend_on()) return 0;
    uint32_t it = BL_ITEM(b, idx), interp = rds32(it);
    if (!interp || item_fading(it)) return 0;
    if (interp_noblend(interp)) return 0;
    uint32_t seq = seq_map_get(interp);
    if (!seq || !seq_is_blend_actor(seq)) return 0;
    pthread_mutex_t *lk;
    BRec *r = brec_get(b, 0, &lk);
    if (!r) return 0;
    int keep = 0;
    for (int i = 0; i < r->n; i++)
        if (r->it[i].interp == interp) keep = r->it[i].smooth > 0.001f;
    pthread_mutex_unlock(lk);
    if (!keep) return 0;
    if (BL_COUNT(b) == 1 && idx == rds8(b + 0xf)) {
        uint32_t stime = rds32(b + 0x20);
        if (stime != NEG_FLT_MAX_BITS) wrs32(it + 0x14, stime);
    }
    __atomic_add_fetch(&blend_stats[0], 1, __ATOMIC_RELAXED);
    wrsf(it + 4, 0);
    wrs8(it + 0xc, PRIO_NONE);
    compute_highs(b);
    wrs8(b + 0xc, rds8(b + 0xc) | 4);   // weights to be computed again
    return 1;
}
// The game's BlendValues divides the blended translation and scale by 1 minus the weight of the items that have none,
// which is their weight only when the normalized weights add up to 1. Most animations have no scale: when the one item
// with a scale (often the game's __TempBlendSequence__) is near 0, weights off 1 by a little give a scale far from 1,
// and when it reaches 0 the bone keeps that scale (whole actors and heads shrunk or grown). The smoothing's clamps (a
// smoothed weight below 0.001 is 0) leave its weights off 1, by up to 0.05 seen; weights written here are brought back
// to a sum of exactly 1.
static void norm_weights(uint32_t b, float *mirror[], int nm) {
    unsigned size = BL_SIZE(b);
    double sum = 0;
    for (unsigned i = 0; i < size; i++) {
        uint32_t it = BL_ITEM(b, i);
        if (rds32(it)) sum += rdsf(it + 8);
    }
    if (!(sum > 0) || fabs(sum - 1) < 1e-6) return;
    for (unsigned i = 0; i < size; i++) {
        uint32_t it = BL_ITEM(b, i);
        if (rds32(it)) wrsf(it + 8, (float)(rdsf(it + 8) / sum));
    }
    for (int k = 0; k < nm; k++) *mirror[k] = (float)(*mirror[k] / sum);
}
// NiBlendTransformInterpolator::Update, at its start (0xa41110): faded items leave; with nothing else left, they all do.
// One item: the game uses it alone, at full weight. Several: the weights computed last time are put back, since the game
// keeps its normalized weights when no weight changed, and those now hold the smoothed ones.
void fme_knvse_blend_update(uint32_t b) {
    if (!is_xform_blend(b)) return;
    __atomic_add_fetch(&blend_updates, 1, __ATOMIC_RELAXED);
    if (!fx) fx = fme_api();
    unsigned size = BL_SIZE(b), live = 0, fading = 0;
    for (unsigned i = 0; i < size; i++) {
        uint32_t it = BL_ITEM(b, i);
        if (!rds32(it)) continue;
        if (item_fading(it)) fading++;
        else live++;
    }
    int actor = blend_is_actor(b);
    if (!fading && !actor) return;
    pthread_mutex_t *lk;
    BRec *r = brec_get(b, BL_COUNT(b) == 1 && blend_on() && actor, &lk);
    if (fading) {
        int on = blend_on();
        for (unsigned i = 0; i < size; i++) {
            uint32_t it = BL_ITEM(b, i), interp = rds32(it);
            if (!interp || !item_fading(it)) continue;
            float sm = 0;
            int late = 0;
            for (int k = 0; r && k < r->n; k++)
                if (r->it[k].interp == interp)
                    sm = r->it[k].smooth, late = r->it[k].since >= 0 && (r->time - r->it[k].since > 1 || r->it[k].faded > 1);
            if (BL_COUNT(b) > MAX_BITEMS) sm = 0;   // not smoothed: nothing fades
            if (late) __atomic_add_fetch(&blend_stats[3], 1, __ATOMIC_RELAXED);
            if (!live || !on || sm <= 0 || late) blend_remove(b, i), __atomic_add_fetch(&blend_stats[1], 1, __ATOMIC_RELAXED);
        }
    }
    if (!r) return;
    if (BL_COUNT(b) == 1) {
        uint32_t it = BL_ITEM(b, rds8(b + 0xf)), interp = rds32(it);
        BItem one = {interp, 1, 1, 0, rdsf(it + 4), rdsf(it + 0x10), -1, 0};
        r->n = 1, r->it[0] = one;
        r->sig = interp * 0x9e3779b1u + rds8(it + 0xc);
    } else
        for (unsigned i = 0; i < size; i++) {
            uint32_t it = BL_ITEM(b, i), interp = rds32(it);
            for (int k = 0; interp && k < r->n; k++)
                if (r->it[k].interp == interp && r->it[k].calc >= 0) wrsf(it + 8, r->it[k].calc);
        }
    if (BL_COUNT(b) > 1) norm_weights(b, NULL, 0);
    pthread_mutex_unlock(lk);
}
// after ComputeNormalizedWeights (0xa4114c): the smoothing itself
void fme_knvse_blend_smooth(uint32_t b, float time) {
    if (!is_xform_blend(b) || !blend_on() || !blend_is_actor(b)) return;
    unsigned size = BL_SIZE(b);
    if (BL_COUNT(b) < 2 || BL_COUNT(b) > MAX_BITEMS) return;
    pthread_mutex_t *lk;
    BRec *r = brec_get(b, 1, &lk);
    if (!r) return;
    float dt = r->time >= 0 && time > r->time ? time - r->time
             : (r->time >= 0 && time == r->time && blend_frame && r->smooth_frame == blend_frame) ? 0
             : 1.0f / 60;
    r->time = time;
    r->smooth_frame = blend_frame;
    BItem now[MAX_BITEMS];
    uint32_t at[MAX_BITEMS];
    int n = 0, off = 0;
    uint32_t sig = 0;
    float input = 0;
    for (unsigned i = 0; i < size && n < MAX_BITEMS; i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        if (!interp) continue;
        BItem x = {interp, -1, 0, 0, -1, 0, -1, 0};
        for (int k = 0; k < r->n; k++)
            if (r->it[k].interp == interp) x = r->it[k];
        if (item_fading(it)) {
            if (x.since < 0) x.since = time, x.faded = 0;
            else x.faded += dt;
        } else {
            x.since = -1, x.faded = 0;
            float w = rdsf(it + 4), s = rdsf(it + 0x10);
            if (x.w >= 0) input = fmaxf(input, fabsf(w - x.w) + fabsf(s - x.spin));
            x.w = w, x.spin = s;
            sig += interp * 0x9e3779b1u + rds8(it + 0xc) * 0x85ebca77u;
            if (interp_noblend(interp)) off = 1;
        }
        at[n] = it, now[n++] = x;
    }
    overlap_weights(b, at, n);
    int changed = sig != r->sig;
    r->sig = sig;
    __atomic_add_fetch(&blend_stats[2], 1, __ATOMIC_RELAXED);
    float moved = 0, before = 0;
    for (int i = 0; i < n; i++) {
        float last = now[i].calc < 0 ? 0 : now[i].calc;
        moved += fabsf(rdsf(at[i] + 8) - last);
        before += last;
    }
    moved *= 0.5f;   // what changed hands
    float take = 0;
    if (!off && before >= 0.001f) {
        // a jump: other items, or the weights swinging much faster than any item's own weight or ease moves
        if (changed || (moved > 0.02f && moved > 3 * input)) take = 1;
        else {
            static Setting *smooth_s;
            if (!smooth_s) smooth_s = setting_named("fBlendSmoothness");
            float sm = smooth_s ? (float)smooth_s->v : 0;
            if (sm > 0 && input * 0.08f <= dt) take = sm > 1 ? 1 : sm;   // not the one-frame cuts of attacks
        }
    }
    float decay = expf(-dt / FADE);
    for (int i = 0; i < n; i++) {
        float calc = rdsf(at[i] + 8), last = now[i].calc < 0 ? 0 : now[i].calc;
        float o = off ? 0 : (now[i].offset + take * (last - calc)) * decay;
        if (fabsf(o) < 0.001f) o = 0;
        float sm = calc + o;
        if (sm < 0.001f) sm = 0;
        now[i].calc = calc, now[i].offset = o, now[i].smooth = sm;
        wrsf(at[i] + 8, sm);
    }
    {
        float *m[MAX_BITEMS];
        for (int i = 0; i < n; i++) m[i] = &now[i].smooth;
        norm_weights(b, m, n);
        // the offsets that are kept are what was written: clamps don't leave a remainder for the frames after
        for (int i = 0; i < n; i++) now[i].offset = now[i].smooth - now[i].calc;
    }
    r->n = n;
    memcpy(r->it, now, sizeof now[0] * (size_t)n);
    pthread_mutex_unlock(lk);
    if (take == 1) {
        static int cnt;
        if (cnt++ < 20) fix_trace("BlendSmoothing", "blend %08X: %d items, %.2f of the weight jumped", b, n, moved);
    }
}

// ---- bFixGaitSwitch / bFixMovementMorphKeys: a new walk or run (another direction, speed, stance or weapon) starts at
// its first frame while the old one cross-fades out wherever it was, so for the blend the legs are mid-stride in two
// different steps. The game lines the two up itself (a morph) only when both animate the same bones and their first
// m: keys match, which few pairs do. After the game's own start (the four TransitionToSequence calls), a gait started
// from nothing over a playing gait begins at the matching point instead: between the same m: text keys when both have
// the same set (bFixMovementMorphKeys), else at the same share of its cycle (bFixGaitSwitch; our own simpler match:
// kNVSE compares the feet). Start and stop animations (_start / _stop) still begin at their start.
static int gait_group(uint32_t seq) {
    static int fwd = -2, fast_r;
    if (fwd == -2) groups_init(), fwd = group_named("Forward"), fast_r = group_named("FastRight");
    unsigned g = SEQ_GROUP(seq);
    if (fwd < 0 || g == 0xffff || (int)(g & 0xff) < fwd || (int)(g & 0xff) > fast_r) return 0;
    const char *n = SEQ_NAME(seq);
    return !(n && (strcasestr(n, "_start") || strcasestr(n, "_stop")));
}
// a sequence's m: text keys, by time (up to 16): each line of a text key on its own, trimmed
typedef char MorphKey[24];
static int morph_keys(uint32_t seq, float *t, MorphKey *txt) {
    uint32_t arr;
    int n = kf_keys(seq, &arr), m = 0;
    for (int i = 0; i < n && m < 16; i++) {
        const char *x = gp(rds32(arr + 8 * i + 4));
        while (x && *x && m < 16) {
            size_t len = strcspn(x, "\r\n");
            const char *l = x;
            x += len;
            x += strspn(x, "\r\n");
            while (len && (*l == ' ' || *l == '\t')) l++, len--;
            while (len && (l[len - 1] == ' ' || l[len - 1] == '\t')) len--;
            if (len < 2 || len >= sizeof txt[0] || strncasecmp(l, "m:", 2)) continue;
            memcpy(txt[m], l, len), txt[m][len] = 0;
            t[m++] = rdsf(arr + 8 * i);
        }
    }
    for (int i = 1; i < m; i++)   // sorted by time
        for (int j = i; j > 0 && t[j] < t[j - 1]; j--) {
            float ft = t[j];
            MorphKey k;
            memcpy(k, txt[j], sizeof k);
            t[j] = t[j - 1], memcpy(txt[j], txt[j - 1], sizeof k);
            t[j - 1] = ft, memcpy(txt[j - 1], k, sizeof k);
        }
    return m;
}
// where `to` is at the point `from` is at time tf, between their shared m: keys; < -1e29 when they don't share them
static float morph_frame(uint32_t from, float tf, uint32_t to) {
    float a[16], b[16];
    MorphKey ka[16], kb[16];
    int na = morph_keys(from, a, ka), nb = morph_keys(to, b, kb);
    if (na < 1 || na != nb) return -1e30f;
    int map[16];
    for (int i = 0; i < na; i++) {   // the same texts, each once
        map[i] = -1;
        for (int j = 0; j < nb; j++)
            if (!strcmp(ka[i], kb[j])) map[i] = j;
        if (map[i] < 0) return -1e30f;
    }
    float ba = rdsf(from + 0x2c), ea = rdsf(from + 0x30), bb = rdsf(to + 0x2c), eb = rdsf(to + 0x30);
    float la = ea - ba, lb = eb - bb;
    if (la <= 0 || lb <= 0) return -1e30f;
    int i = na - 1;   // the last key at or before tf, cyclically
    for (int k = 0; k < na; k++)
        if (a[k] <= tf) i = k;
    int i2 = (i + 1) % na;
    float a0 = a[i], a1 = a[i2] + (i2 <= i ? la : 0), t = tf < a0 ? tf + la : tf;
    float b0 = b[map[i]], b1 = b[map[i2]];
    if (b1 <= b0) b1 += lb;
    float f = a1 > a0 ? (t - a0) / (a1 - a0) : 0, r = b0 + f * (b1 - b0);
    while (r >= eb) r -= lb;
    return r;
}
static void fix_gait_switch(const Start *s) {
    int morph = FIX_ON("bFixMovementMorphKeys"), gait = FIX_ON("bFixGaitSwitch");
    if (!morph && !gait) return;
    uint32_t src = s->current, dst = s->dest;
    if (s->dest_state != 0 || (s->current_state != 1 && s->current_state != 2) || rds32(dst + 0x44) != 2) return;
    if (!gait_group(src) || !gait_group(dst) || rds32(src + 0x24) != 0 || rds32(dst + 0x24) != 0) return;   // both loop
    if (kf_no_fix(dst)) return;
    float ts = rdsf(src + 0x3c), bs = rdsf(src + 0x2c), es = rdsf(src + 0x30), bd = rdsf(dst + 0x2c), ed = rdsf(dst + 0x30);
    if (es <= bs || ed <= bd || ts < bs || ts > es) return;
    float frame = morph ? morph_frame(src, ts, dst) : -1e30f;
    const char *how = "m: keys";
    if (frame < -1e29f) {
        if (!gait) return;
        frame = bd + (ts - bs) / (es - bs) * (ed - bd), how = "step";
    }
    float freq = rdsf(dst + 0x28), t = rdsf(s->ad + 0xd0);
    wrsf(dst + 0x48, (freq > 0 ? frame / freq : frame) - t);
    static int n;
    if (n++ < 20)
        fix_trace(how[0] == 'm' ? "MovementMorphKeys" : "GaitSwitch", "%s at %.2f -> %s at %.2f (%s)", SEQ_NAME(src), ts,
                  SEQ_NAME(dst), frame, how);
}

// ---- bFixBlendFromPose: when the game cuts a section's animation off at once (AnimData::ClearGroup with no blend time)
// and starts the next, it blends to it from a still snapshot of the pose (NiControllerManager::BlendFromPose), holding
// the new animation at its first frame for the blend. The bones stop moving for that time. With blend smoothing on,
// the new animation eases in instead, and the animations that were cut come back for the blend and ease out from where
// they were. Still done the game's way: a restart of the animation that was cut, a start past its first frame or in
// step with another, an actor down, unconscious or dead (the ragdoll's pose is only in the snapshot), and the Pip-Boy
// and idles (timed against the snapshot blend).
typedef struct {
    uint32_t ad, seq, state, frame;
    float start, end;
} Cut;
static __thread Cut cuts[8];
static __thread int ncuts;
// AnimData::ClearGroup's two DeactivateSequence calls (0x496208, 0x4961de), before them
void fme_knvse_cut(uint32_t ad, uint32_t seq, float ease) {
    if (ease > 0 || !seq || !ad || !rds32(seq + 0x44)) return;
    int w = 0;
    for (int i = 0; i < ncuts; i++)   // a cut belongs to the start that follows in the same frame
        if (cuts[i].frame == blend_frame && cuts[i].seq != seq) cuts[w++] = cuts[i];
    ncuts = w;
    if (ncuts < 8) cuts[ncuts++] = (Cut){ad, seq, rds32(seq + 0x44), blend_frame, rdsf(seq + 0x4c), rdsf(seq + 0x50)};
}
static int posed_by_ragdoll(uint32_t ad) {
    uint32_t a = AD_ACTOR(ad), proc = is_actor(a) ? rds32(a + 0x68) : 0;
    if (!is_actor(a) || rds32(a + 0x108) != 0) return 1;   // life state: not alive and well
    return proc && rds32(proc + 0x28) <= 1 && rds8(proc + 0x13c) != 0;   // knocked down / getting up
}
// NiControllerManager::BlendFromPose (0xa2f800), at its start: from AnimData's start of a group (returns to 0x4953e4,
// the AnimData at the caller's ebp-0x5c). 1: handled, the result in *ok.
int fme_knvse_blend_from_pose(uint32_t mgr, uint32_t ad, uint32_t args, int *ok) {
    int mine = ncuts;
    ncuts = 0;
    if (!FIX_ON("bFixBlendFromPose") || !blend_on() || !ad) return 0;
    if (!fx) fx = fme_api();
    uint32_t seq = rds32(args), sync = rds32(args + 0x10);
    float dest_frame = rdsf(args + 4), dur = rdsf(args + 8);
    if (!seq || dest_frame != 0 || sync || posed_by_ragdoll(ad)) return 0;
    static int pip = -2, pipc, dyn, spec;
    if (pip == -2) groups_init(), pip = group_named("PipBoy"), pipc = group_named("PipBoyChild"), dyn = group_named("DynamicIdle"), spec = group_named("SpecialIdle");
    unsigned g = SEQ_GROUP(seq) & 0xff;
    if (SEQ_GROUP(seq) == 0xffff || (int)g == pip || (int)g == pipc || (int)g == dyn || (int)g == spec) return 0;
    Cut mycuts[8];
    int n = 0;
    for (int i = 0; i < mine; i++) {
        if (cuts[i].ad != ad || cuts[i].frame != blend_frame) continue;
        if (cuts[i].seq == seq) return 0;   // started over: nothing of its own to fade
        mycuts[n++] = cuts[i];
    }
    uint32_t q[6] = {seq, 0, 1, fbits(rdsf(seq + 0x1c)), fbits(dur), 0};
    if (!(fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff)) return 0;
    for (int i = 0; i < n; i++) {
        Cut *k = &mycuts[i];
        if (rds32(k->seq + 0x44) != 0 || k->state < 1 || k->state > 3) continue;
        uint32_t a[6] = {k->seq, 0, 0, fbits(rdsf(k->seq + 0x1c)), fbits(0), 0};   // where the cut left it
        if (!(fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, a) & 0xff)) continue;
        if (k->state == 3) {   // an ease-out goes on as it was
            wrs32(k->seq + 0x44, 3), wrsf(k->seq + 0x4c, k->start), wrsf(k->seq + 0x50, k->end);
            continue;
        }
        uint32_t d[2] = {k->seq, fbits(dur)};
        fx->call_this(FNV_MGR_DEACTIVATE, mgr, 2, d);
    }
    static int cnt;
    if (cnt++ < 20) fix_trace("BlendFromPose", "%s eases in over %.2fs; %d cut animations ease out", SEQ_NAME(seq), dur, n);
    *ok = 1;
    return 1;
}

// ---- bFixNPCLoopingReloads: NPCs with a weapon that reloads one round at a time (shotguns, the lever-action guns) get
// their whole clip at once and play a single round of the reload, or the reload's start without the rounds after it.
// Here an NPC's reload goes like the player's: Actor::Reload starts the loop (the start group, recorded as a looping
// reload) and leaves the clip as it was, remembering how full it is to get; each round of the loop
// (Actor::HandlePostAnimationActions) then loads one round into the clip, up to that; and the last round plays to its
// end instead of being started over. Only for NPCs that have the start animation for their weapon.
#define FNV_RELOAD_GROUP 0x0051e2a0u   // TESObjectWEAP::GetReloadAnimGroup(clip mod) (thiscall)
#define FNV_IS_RELOAD_LOOP 0x004938c0u // TESObjectWEAP's reload loops (thiscall)
#define ACTION_RELOAD_LOOP 0x11u
typedef struct {
    uint32_t actor;
    int target;
} LoopTarget;
static LoopTarget loop_targets[64];
static pthread_mutex_t loop_lock = PTHREAD_MUTEX_INITIALIZER;
static int *loop_target(uint32_t actor, int make) {   // called with loop_lock held
    LoopTarget *free_ = NULL;
    for (int i = 0; i < 64; i++) {
        if (loop_targets[i].actor == actor) return &loop_targets[i].target;
        if (!free_ && (!loop_targets[i].actor || !loop_targets[i].target)) free_ = &loop_targets[i];
    }
    if (!make) return NULL;
    if (!free_) free_ = &loop_targets[actor % 64];
    free_->actor = actor, free_->target = 0;
    return &free_->target;
}
static int reload_groups(int *w_start, int *z_start, int *w, int *z) {
    static int ws = -2, zs, w_, z_;
    if (ws == -2) groups_init(), ws = group_named("ReloadWStart"), zs = group_named("ReloadZStart"), w_ = group_named("ReloadW"), z_ = group_named("ReloadZ");
    *w_start = ws, *z_start = zs, *w = w_, *z = z_;
    return ws >= 0 && zs >= 0 && w_ >= 0 && z_ >= 0;
}
static int npc_plays_loop(uint32_t actor, uint32_t weapon, int clip_mod) {
    if (!FIX_ON("bFixNPCLoopingReloads") || !is_actor(actor) || actor == player() || weapon < 0x10000 ||
        FORM_TYPE(weapon) != 0x28 || !reload_loops(weapon, clip_mod))
        return 0;
    if (!fx) fx = fme_api();
    if (!FIX_ON("bFixModReloadAnims") && !(fx->call_this(FNV_IS_RELOAD_LOOP, weapon, 0, NULL) & 0xff)) return 0;
    int ws, zs, w, z;
    if (!reload_groups(&ws, &zs, &w, &z)) return 0;
    uint32_t a[1] = {(uint32_t)clip_mod != 0};
    int start = (int)fx->call_this(FNV_RELOAD_GROUP, weapon, 1, a) - (w - ws);
    if (start < ws || start > zs) return 0;
    uint32_t q[4] = {(uint32_t)start, 0, 0, 0};
    return (int)(fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xff) == start;
}
// Actor::Reload, reloading now (after GetReloadAnimGroup, 0x8a8602): the loop's start group for an NPC
uint32_t fme_knvse_npc_reload_group(uint32_t actor, uint32_t weapon, uint32_t clip_mod, uint32_t group) {
    int ws, zs, w, z;
    if (!npc_plays_loop(actor, weapon, (int)(clip_mod & 0xff)) || !reload_groups(&ws, &zs, &w, &z)) return group;
    return group - (uint32_t)(w - ws);
}
// Actor::Reload's SetAnimActionAndSequence (0x8a8650, 0x8a879d): an NPC's loop start is recorded as a looping reload
void fme_knvse_npc_reload_action(uint32_t actor, uint32_t group, uint32_t args) {
    int ws, zs, w, z;
    if (!FIX_ON("bFixNPCLoopingReloads") || !is_actor(actor) || actor == player() || !reload_groups(&ws, &zs, &w, &z)) return;
    int g = (int)(group & 0xff);
    if (g >= ws && g <= zs && rds32(args) == 9) {
        wrs32(args, ACTION_RELOAD_LOOP);
        static int n;
        if (n++ < 20) fix_trace("NPCLoopingReloads", "%08X starts a looping reload (%s)", FORM_ID(actor), group_names[g]);
    }
}
// Actor::Reload's clip fill (0x8a86f4, the round count at [args]): an NPC's looping reload keeps the clip and aims for it
void fme_knvse_npc_clip_fill(uint32_t actor, uint32_t weapon, uint32_t type, uint32_t clip_mod, uint32_t clip, uint32_t args) {
    if (!type || !clip || !npc_plays_loop(actor, weapon, (int)(clip_mod & 0xff))) return;
    int rounds = (int)rds32(args), now = (int)rds32(clip + 4);
    pthread_mutex_lock(&loop_lock);
    int *t = loop_target(actor, 1);
    *t = rounds;
    pthread_mutex_unlock(&loop_lock);
    if (now < rounds) wrs32(args, (uint32_t)now);
    static int n;
    if (n++ < 20) fix_trace("NPCLoopingReloads", "%08X reload: clip %d, aiming for %d", FORM_ID(actor), now, rounds);
}
// HandlePostAnimationActions after a round (0x8bab12, the ammo carried in eax): an NPC may load up to the reload's aim
static __thread int round_carried;
uint32_t fme_knvse_npc_round_ammo(uint32_t actor, uint32_t clip, uint32_t clip_rounds, uint32_t carried) {
    round_carried = (int)carried;
    if (!is_actor(actor) || actor == player() || !FIX_ON("bFixNPCLoopingReloads")) return carried;
    pthread_mutex_lock(&loop_lock);
    int *t = loop_target(actor, 0), aim = t ? *t : 0;
    if (t && aim) {
        int next = (clip ? (int)rds32(clip + 4) : 0) + 1;
        if (next >= aim || next >= (int)clip_rounds) *t = 0;   // this is the last round
    }
    pthread_mutex_unlock(&loop_lock);
    if (aim) {
        static int n;
        if (n++ < 30) fix_trace("NPCLoopingReloads", "%08X round: clip %d of %d, aiming for %d, carries %d", FORM_ID(actor),
                                clip ? (int)rds32(clip + 4) : -1, (int)clip_rounds, aim, (int)carried);
    }
    return aim ? (uint32_t)aim : carried;
}
// its load of the round (0x8bab52, QueueEquipObject: it doesn't change an NPC's clip): the clip gets it. 1: skip the call
// (more than the NPC carries: a weapon that uses no ammo)
static __thread uint32_t pending_clip;
static __thread int pending_rounds;
int fme_knvse_npc_load_round(uint32_t actor, uint32_t clip, uint32_t clip_rounds, uint32_t rounds) {
    pending_clip = 0;
    if (!is_actor(actor) || actor == player() || !FIX_ON("bFixNPCLoopingReloads")) return 0;
    if (clip && (int)rounds <= (int)clip_rounds) pending_clip = clip, pending_rounds = (int)rounds, wrs32(clip + 4, rounds);
    return (int)rounds > round_carried;
}
void fme_knvse_npc_load_round_after(void) {   // 0x8bab57
    if (pending_clip) wrs32(pending_clip + 4, (uint32_t)pending_rounds);
    pending_clip = 0;
}
// after the last round (0x8babfb, its PlayGroup of the idle): an NPC's last round plays to its end as a plain reload
// instead of the game starting it over. 1: the rest of that is skipped.
int fme_knvse_npc_loop_end(uint32_t actor, uint32_t ad) {
    int ws, zs, w, z;
    if (!is_actor(actor) || actor == player() || !ad || !FIX_ON("bFixNPCLoopingReloads") || !reload_groups(&ws, &zs, &w, &z)) return 0;
    uint32_t round = AD_SEQ(ad, 4);
    unsigned g = round ? SEQ_GROUP(round) : 0xffff;
    if (g == 0xffff || (int)(g & 0xff) < w || (int)(g & 0xff) > z) return 0;
    if (!fx) fx = fme_api();
    uint32_t a[2] = {9, round};
    fx->call_this(FNV_SET_ACTION_SEQ, actor, 2, a);
    static int n;
    if (n++ < 20) fix_trace("NPCLoopingReloads", "%08X: last round %s plays to its end", FORM_ID(actor), SEQ_NAME(round));
    return 1;
}

// ---- bFixSpineBlendBug (with blend smoothing): when the weapon section moves on (attack to aim, aim to iron sights),
// AnimData::BlendOut ends the aim up and aim down layers (0x4996e7), and the game then starts them again from nothing,
// so the spine drops to level and comes back up. Here BlendOut leaves them, and an aim, aim up or aim down started over
// another animation of its section cross-fades from it over the aim's blend-in time (AnimData::TransitionToSequence,
// 0x4949a0, at its start). Where the next group has no up or down layer (no sequence passed for that section), both
// layers end with the default blend.
#define FNV_CLEAR_GROUP 0x00496080u   // AnimData::ClearGroup(section, blend) (thiscall)
int fme_knvse_spine_skip_clear(void) {
    return FIX_ON("bFixSpineBlendBug") && blend_on();
}
static int aim_group(unsigned g) {
    static int aim = -2, last;
    if (aim == -2) groups_init(), aim = group_named("Aim"), last = group_named("AimISDown");
    return aim >= 0 && (int)(g & 0xff) >= aim && (int)(g & 0xff) <= last;
}
// 1: the start is done here (the sequence's caller gets dest)
int fme_knvse_aim_start(uint32_t ad, uint32_t dest, int seqtype) {
    if (!ad || !fme_knvse_spine_skip_clear()) return 0;
    if (!fx) fx = fme_api();
    if (!dest) {
        if (seqtype == 5 || seqtype == 6) {
            float b = rdsf(FNV_DEFAULT_BLEND + 4);
            for (uint32_t t = 5; t <= 6; t++)
                if (AD_SEQ(ad, t)) {
                    uint32_t a[2] = {t, fbits(b)};
                    fx->call_this(FNV_CLEAR_GROUP, ad, 2, a);
                }
        }
        return 0;
    }
    unsigned g = SEQ_GROUP(dest);
    if (g == 0xffff || !aim_group(g)) return 0;
    int t = group_seq_type(g & 0xff);
    if (t < 4 || t > 6 || (seqtype >= 0 && seqtype != t)) return 0;
    uint32_t src = AD_SEQ(ad, t);
    if (!src || src == dest || SEQ_STATE(dest) != 0 || kf_no_fix(dest)) return 0;
    float weight = rdsf(dest + 0x1c);
    uint32_t actor = AD_ACTOR(ad), proc = is_actor(actor) ? rds32(actor + 0x68) : 0;
    if (t != 4 && !ad_is_1st(ad) && proc && rds32(proc + 0x28) == 0) {   // up / down: the weight the process gives them
        uint32_t cur = rds32(proc + 0x1c4 + 4u * (unsigned)(t - 4));
        if (cur) weight = rdsf(cur + 0x1c), wrsf(dest + 0x1c, weight);
    }
    float blend = group_blend_in(dest);
    uint32_t mgr = AD_MGR(ad);
    uint32_t q[6] = {dest, 0, 1, fbits(weight), fbits(blend), 0};
    if (!(fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff)) return 0;
    if (SEQ_STATE(src) == 1 || SEQ_STATE(src) == 2) {
        uint32_t d[2] = {src, fbits(blend)};
        fx->call_this(FNV_MGR_DEACTIVATE, mgr, 2, d);
    }
    wrs32(ad + 0xe0 + 4u * (unsigned)t, dest);
    wrs16(ad + 0x4c + 2u * (unsigned)t, (uint16_t)g);
    wrs32(ad + 0x5c + 4u * (unsigned)t, 0);
    static int n;
    if (n++ < 20) fix_trace("SpineBlendBug", "%s -> %s over %.2fs", SEQ_NAME(src), SEQ_NAME(dest), blend);
    return 1;
}

// ---- bMovementTransitions (with blend smoothing): the player's walk and run start and stop clips (_start / _stop
// files of a set, beside the gait group's own file). In the third person view only: there the camera follows the
// skeleton that plays them.
// Start: when a gait group starts from standing (the movement section empty, turning, or a stop at least half done,
// and no gait still holding half the weight), a start clip plays in its place under the gait's group, and the gait
// is queued for the section (queuedGroupIDs +0x9c, their states +0xac), which Animation::Update starts at the clip's
// end. Stop: when Actor::PickAnimations blends out the walk or run (AnimData::BlendOut, 0x4994f0, from 0x897735), a
// stop clip cross-fades in under the gait's group instead and plays to its end; walking again replaces it (its state
// reads as inactive to PickAnimations' is-it-playing test, 0x897265). While a clip eases in, its section clock runs
// (0x491b1b) and the actor moves by root motion, not the group's average speed (0x492e13).
typedef struct {
    uint32_t ad, seq;
    int kind;
} MTrans;
static MTrans mtrans[16];
static int nmtrans;
static pthread_mutex_t mt_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct {
    uint32_t ad, seq;
    unsigned group;
} mt_pending;   // a start clip handed to TransitionToSequence, for its return
static int mt_on(void) {
    return FIX_ON("bMovementTransitions") && blend_on();
}
static int mt_kind(uint32_t seq) {
    if (!seq || !nmtrans) return 0;
    int k = 0;
    pthread_mutex_lock(&mt_lock);
    for (int i = 0; i < nmtrans; i++) {
        MTrans *m = &mtrans[i];
        if (SEQ_STATE(m->seq) == 0 && AD_SEQ(m->ad, 1) != m->seq) {   // done
            mtrans[i--] = mtrans[--nmtrans];
            continue;
        }
        if (m->seq == seq) k = m->kind;
    }
    pthread_mutex_unlock(&mt_lock);
    return k;
}
static void mt_mark(uint32_t ad, uint32_t seq, int kind) {
    pthread_mutex_lock(&mt_lock);
    int i;
    for (i = 0; i < nmtrans && mtrans[i].seq != seq; i++)
        ;
    if (i == nmtrans && nmtrans < 16) nmtrans++;
    if (i < 16) mtrans[i] = (MTrans){ad, seq, kind};
    pthread_mutex_unlock(&mt_lock);
}
static int mt_player(uint32_t ad) {
    uint32_t a = ad ? AD_ACTOR(ad) : 0;
    return a && a == player() && ad == anim_data_3rd(a) && !player_in_1st() && !rds8(ad + 0x120);   // noBlend
}
static float seq_progress(uint32_t seq) {
    float b = rdsf(seq + 0x2c), e = rdsf(seq + 0x30), t = rdsf(seq + 0x3c);
    if (!(e > b) || !(t > -1e30f) || !(rdsf(seq + 0x48) > -1e30f)) return 0;
    float p = (t - b) / (e - b);
    return p < 0 ? 0 : p > 1 ? 1 : p;
}
static float seq_weight_now(uint32_t seq, float now) {
    int st = (int)SEQ_STATE(seq);
    float w = rdsf(seq + 0x1c), s = rdsf(seq + 0x4c), e = rdsf(seq + 0x50);
    if (st == 0) return 0;
    if (st != 2 && st != 3) return w;
    float f = s > -1e30f && e > s ? (now - s) / (e - s) : 0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    return w * (st == 2 ? f : 1 - f);
}
static int mt_standing(uint32_t ad) {
    uint32_t cur = AD_SEQ(ad, 1);
    if (cur) {
        unsigned g = SEQ_GROUP(cur);
        const char *gn = g != 0xffff ? group_names[g & 0xff] : NULL;
        int turning = gn && !strncasecmp(gn, "Turn", 4);
        if (!turning && !(mt_kind(cur) == K_STOP && seq_progress(cur) >= 0.5f)) return 0;
    }
    uint32_t mgr = AD_MGR(ad), arr = mgr ? rds32(mgr + 0x38) : 0;
    uint16_t n = mgr ? rds16(mgr + 0x3e) : 0;
    float now = rdsf(ad + 0xd0);
    for (uint32_t i = 0; arr && i < n; i++) {
        uint32_t s = rds32(arr + 4 * i);
        if (!s || SEQ_STATE(s) == 0 || !gait_group(s)) continue;
        if (seq_weight_now(s, now) >= 0.5f) return 0;
    }
    return 1;
}
static uint32_t mt_clip(uint32_t ad, unsigned group, int kind) {
    if (!nentries) return 0;
    Choice ch;
    pthread_mutex_lock(&reg_lock);
    int found = choose_kind(ad, (int)group, NULL, &ch, kind);
    pthread_mutex_unlock(&reg_lock);
    return found ? actor_sequence(ad, ch.path) : 0;
}
static int is_gait_id(unsigned g) {
    static int fwd = -2, fast_r;
    if (fwd == -2) groups_init(), fwd = group_named("Forward"), fast_r = group_named("FastRight");
    return g != 0xffff && fwd >= 0 && (int)(g & 0xff) >= fwd && (int)(g & 0xff) <= fast_r;
}
// TransitionToSequence(dest, group, section) about to start a gait: a start clip in its place
uint32_t fme_knvse_mt_start(uint32_t ad, uint32_t dest, unsigned group, int seqtype) {
    mt_pending.ad = 0;
    if (!dest || !mt_player(ad) || !is_gait_id(group) || !mt_on()) return dest;
    if ((seqtype >= 0 ? seqtype : group_seq_type(group & 0xff)) != 1) return dest;
    if (AD_SEQ(ad, 1) == dest || (rds16(ad + 0x4c + 2) == group && mt_kind(AD_SEQ(ad, 1)) == K_START)) return dest;
    if (!mt_standing(ad)) return dest;
    uint32_t start = mt_clip(ad, group, K_START);
    if (!start || SEQ_STATE(start) != 0) return dest;
    mt_mark(ad, start, K_START);
    mt_pending.ad = ad, mt_pending.seq = start, mt_pending.group = group;
    static int n;
    if (n++ < 20) fix_trace("MovementTransitions", "start %s before %s", SEQ_NAME(start), SEQ_NAME(dest));
    return start;
}
// after it: the gait queued for the clip's end
void fme_knvse_mt_start_after(uint32_t ad) {
    if (!mt_pending.ad || mt_pending.ad != ad) return;
    mt_pending.ad = 0;
    if (AD_SEQ(ad, 1) != mt_pending.seq) return;
    wrs16(ad + 0x4c + 2, (uint16_t)mt_pending.group);
    wrs16(ad + 0x9c + 2, (uint16_t)mt_pending.group);
    wrs32(ad + 0xac + 4, 0xffffffffu);
}
// AnimData::BlendOut(section, ...) from PickAnimations: 1 skips it (a stop clip plays, or still plays)
int fme_knvse_mt_blend_out(uint32_t ad, uint32_t section) {
    if (section != 1 || !mt_player(ad) || !mt_on()) return 0;
    uint32_t cur = AD_SEQ(ad, 1);
    if (!cur) return 0;
    int k = mt_kind(cur);
    if (k == K_STOP) return SEQ_STATE(cur) != 0 && seq_progress(cur) < 1.0f;
    if (k || !gait_group(cur)) return 0;
    unsigned g = rds16(ad + 0x4c + 2);
    if (!is_gait_id(g)) g = SEQ_GROUP(cur);
    if (!is_gait_id(g)) return 0;
    uint32_t stop = mt_clip(ad, g, K_STOP);
    if (!stop || stop == cur || SEQ_STATE(stop) != 0) return 0;
    if (!fx) fx = fme_api();
    float blend = group_blend_in(stop), speed = rdsf(ad + 0x10c);
    if (speed > 0.01f && speed < 100) blend /= speed;   // the section's clock runs at the move speed
    uint32_t mgr = AD_MGR(ad), q[6] = {stop, 0, 1, fbits(rdsf(stop + 0x1c)), fbits(blend), 0};
    if (!(fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff)) return 0;
    if (SEQ_STATE(cur) == 1 || SEQ_STATE(cur) == 2) {
        uint32_t d[2] = {cur, fbits(blend)};
        fx->call_this(FNV_MGR_DEACTIVATE, mgr, 2, d);
    }
    mt_mark(ad, stop, K_STOP);
    wrs32(ad + 0xe0 + 4, stop);
    wrs16(ad + 0x4c + 2, (uint16_t)g);
    wrs32(ad + 0x5c + 4, 0);
    wrs16(ad + 0x9c + 2, 0xff);
    static int n;
    if (n++ < 20) fix_trace("MovementTransitions", "stop %s after %s over %.2fs", SEQ_NAME(stop), SEQ_NAME(cur), blend);
    return 1;
}
// GetState of the section's sequence in PickAnimations' is-it-playing test: a stop clip reads as inactive
uint32_t fme_knvse_mt_picked_state(uint32_t seq, uint32_t state) {
    return nmtrans && mt_kind(seq) == K_STOP ? 0 : state;
}
// GetState of the movement sequence in Animation::Update: easing in (2) or a transition's destination (5) reads as
// animating while a start or stop clip plays or fades in its manager
uint32_t fme_knvse_mt_root_state(uint32_t seq, uint32_t state) {
    if ((state != 2 && state != 5) || !nmtrans || !seq || !(mt_kind(seq) || gait_group(seq))) return state;
    uint32_t mgr = rds32(seq + 0x40);
    int on = 0;
    pthread_mutex_lock(&mt_lock);
    for (int i = 0; i < nmtrans && !on; i++)
        on = rds32(mtrans[i].seq + 0x40) == mgr && SEQ_STATE(mtrans[i].seq) != 0;
    pthread_mutex_unlock(&mt_lock);
    return on ? 1 : state;
}

// ---- bAimTransitions (with blend smoothing and bFixSpineBlendBug): the player's _start / _stop clips of an aim in
// the sights group (1hpaimis_start.kf: hip to sights, 1hpaimis_stop.kf: sights to hip). Switching between the aim
// and the aim in the sights (AnimData::TransitionToSequence, 0x4949a0) plays the clip instead, under the aim group
// asked for. Switching back while it plays: the other clip takes over from the point the weapon has reached, or
// without one the clip plays backwards. Once the clip is where the aim wanted has the weapon (or the aim wanted
// changes), the weapon section is blended out and the game starts that aim, as from any other animation. Firing waits
// while a clip plays (Actor::FiresWeapon's aim state test, 0x894388).
#define FNV_BLEND_OUT 0x004994f0u   // AnimData::BlendOut(section, bool) (thiscall)
typedef struct {
    uint32_t ad, seq;
    int kind, rev;
} AimClip;
static AimClip aclips[8];
static int naclips;
static pthread_mutex_t ac_lock = PTHREAD_MUTEX_INITIALIZER;
static int at_on(void) {
    return FIX_ON("bAimTransitions") && FIX_ON("bFixSpineBlendBug") && blend_on();
}
static int ac_get(uint32_t seq, int *rev) {
    if (!seq || !naclips) return 0;
    int k = 0;
    pthread_mutex_lock(&ac_lock);
    for (int i = 0; i < naclips; i++) {
        AimClip *a = &aclips[i];
        if (SEQ_STATE(a->seq) == 0 && AD_SEQ(a->ad, 4) != a->seq) {
            aclips[i--] = aclips[--naclips];
            continue;
        }
        if (a->seq == seq) {
            k = a->kind;
            if (rev) *rev = a->rev;
        }
    }
    pthread_mutex_unlock(&ac_lock);
    return k;
}
static void ac_set(uint32_t ad, uint32_t seq, int kind, int rev) {
    pthread_mutex_lock(&ac_lock);
    int i;
    for (i = 0; i < naclips && aclips[i].seq != seq; i++)
        ;
    if (i == naclips && naclips < 8) naclips++;
    if (i < 8) aclips[i] = (AimClip){ad, seq, kind, rev};
    pthread_mutex_unlock(&ac_lock);
}
static int aim_base(unsigned g) {   // 1 Aim, 2 AimIS
    static int aim = -2, aimis;
    if (aim == -2) groups_init(), aim = group_named("Aim"), aimis = group_named("AimIS");
    if (g == 0xffff || aim < 0) return 0;
    return (int)(g & 0xff) == aim ? 1 : (int)(g & 0xff) == aimis ? 2 : 0;
}
static int at_player(uint32_t ad) {
    uint32_t a = ad ? AD_ACTOR(ad) : 0;
    return a && a == player() && (ad == anim_data_3rd(a) || ad == anim_data_1st());
}
static float clip_time(uint32_t ad, uint32_t clip) {
    return rdsf(clip + 0x48) + rdsf(ad + 0xd0);
}
static float clip_clamped(uint32_t ad, uint32_t clip) {
    float t = clip_time(ad, clip), b = rdsf(clip + 0x2c), e = rdsf(clip + 0x30);
    return t < b ? b : t > e ? e : t;
}
static void clip_set_time(uint32_t ad, uint32_t clip, float t) {
    wrsf(clip + 0x48, t - rdsf(ad + 0xd0));
    wrsf(clip + 0x34, t), wrsf(clip + 0x38, t), wrsf(clip + 0x3c, t);
}
static int heads_to_sights(int kind, int rev) {
    return (kind == K_START) != (rev != 0);
}
static float sights_progress(uint32_t ad, uint32_t clip, int kind) {
    float b = rdsf(clip + 0x2c), e = rdsf(clip + 0x30), f = e > b ? (clip_clamped(ad, clip) - b) / (e - b) : 1;
    return kind == K_START ? f : 1 - f;
}
static int clip_at_end(uint32_t ad, uint32_t clip, int rev) {
    float t = clip_time(ad, clip);
    return rev ? t <= rdsf(clip + 0x2c) + 1e-4f : t >= rdsf(clip + 0x30) - 1e-4f;
}
static void aim_make_current(uint32_t ad, uint32_t seq, unsigned group) {
    wrs32(ad + 0xe0 + 4 * 4, seq);
    wrs16(ad + 0x4c + 2 * 4, (uint16_t)group);
    wrs32(ad + 0x5c + 4 * 4, 0);
    uint32_t a = AD_ACTOR(ad), proc = rds32(a + 0x68);
    if (!ad_is_1st(ad) && proc && rds32(proc + 0x28) == 0) wrs32(proc + 0x1c4, seq);   // the aim weighted by pitch
}
static int aim_play(uint32_t ad, uint32_t clip, int kind, uint32_t from, float fraction, unsigned group) {
    if (!clip || SEQ_STATE(clip) != 0) return 0;
    if (!fx) fx = fme_api();
    float b = rdsf(clip + 0x2c), e = rdsf(clip + 0x30), blend = group_blend_in(clip);
    uint32_t mgr = AD_MGR(ad), q[6] = {clip, 0, 1, fbits(rdsf(clip + 0x1c)), fbits(blend), 0};
    if (!(fx->call_this(FNV_MGR_ACTIVATE, mgr, 6, q) & 0xff)) return 0;
    if (from && (SEQ_STATE(from) == 1 || SEQ_STATE(from) == 2)) {
        uint32_t d[2] = {from, fbits(blend)};
        fx->call_this(FNV_MGR_DEACTIVATE, mgr, 2, d);
    }
    clip_set_time(ad, clip, b + fraction * (e - b));
    ac_set(ad, clip, kind, 0);
    aim_make_current(ad, clip, group);
    static int n;
    if (n++ < 20)
        fix_trace("AimTransitions", "%s from %.2f of its length, after %s", SEQ_NAME(clip), fraction, from ? SEQ_NAME(from) : "-");
    return 1;
}
// TransitionToSequence to an aim or an aim in the sights: the clip that plays instead, or 0
uint32_t fme_knvse_aim_switch(uint32_t ad, uint32_t to) {
    if (!to || !at_player(ad) || !at_on()) return 0;
    unsigned group = SEQ_GROUP(to);
    int tb = aim_base(group);
    uint32_t from = AD_SEQ(ad, 4);
    if (!tb || !from || from == to) return 0;
    int to_sights = tb == 2, rev = 0, k = ac_get(from, &rev);
    if (k) {
        if (heads_to_sights(k, rev) == to_sights) {
            if (clip_at_end(ad, from, rev)) return 0;   // there: the aim starts as after any other animation
            wrs16(ad + 0x4c + 2 * 4, (uint16_t)group);
            return from;
        }
        float prog = sights_progress(ad, from, k);
        int nk = to_sights ? K_START : K_STOP;
        uint32_t other = mt_clip(ad, SEQ_GROUP(from), nk);
        if (other && other != from && aim_play(ad, other, nk, from, to_sights ? prog : 1 - prog, group)) return other;
        clip_set_time(ad, from, clip_clamped(ad, from));   // back the way it came
        ac_set(ad, from, k, !rev);
        wrs16(ad + 0x4c + 2 * 4, (uint16_t)group);
        return from;
    }
    if (aim_base(SEQ_GROUP(from)) != (to_sights ? 1 : 2)) return 0;
    int kind = to_sights ? K_START : K_STOP;
    uint32_t clip = mt_clip(ad, to_sights ? group : SEQ_GROUP(from), kind);
    return clip && clip != from && aim_play(ad, clip, kind, from, 0, group) ? clip : 0;
}
// every frame: a clip that is where the aim wanted has the weapon, or heads the other way, makes way for that aim
static void aim_transitions_frame(uint32_t pl) {
    if (!naclips || !at_on()) return;
    uint32_t proc = rds32(pl + 0x68);
    if (!proc || rds32(proc + 0x28) != 0) return;
    int aiming = rds8(proc + 0x228) != 0;
    uint32_t ads[2] = {anim_data_3rd(pl), anim_data_1st()};
    for (int i = 0; i < 2; i++) {
        uint32_t ad = ads[i], clip = ad ? AD_SEQ(ad, 4) : 0;
        int rev = 0, k = ac_get(clip, &rev), st = clip ? (int)SEQ_STATE(clip) : 0;
        if (!k || st == 0 || st == 3) continue;
        if (heads_to_sights(k, rev) != aiming || clip_at_end(ad, clip, rev)) {
            uint32_t a[2] = {4, 0};
            fx->call_this(FNV_BLEND_OUT, ad, 2, a);
        }
    }
}
// Animation::Update, a section's clock (0x491b1b): a clip played backwards runs back as fast as it would run forward
void fme_knvse_aim_clock(uint32_t ad, uint32_t seq, uint32_t step_bits) {
    if (!naclips || !ad || seq != AD_SEQ(ad, 4)) return;
    float step;
    memcpy(&step, &step_bits, 4);
    pthread_mutex_lock(&ac_lock);
    for (int i = 0; i < naclips; i++)
        if (aclips[i].ad == ad && aclips[i].rev && SEQ_STATE(aclips[i].seq) != 0 && rdsf(aclips[i].seq + 0x48) > -1e30f)
            wrsf(aclips[i].seq + 0x48, rdsf(aclips[i].seq + 0x48) - 2 * step);
    pthread_mutex_unlock(&ac_lock);
}
// Actor::FiresWeapon's test that the aim has blended in: not while a clip plays in the view's skeleton
uint32_t fme_knvse_aim_fire_state(uint32_t seq, uint32_t state) {
    if (!naclips || !seq) return state;
    uint32_t pl = player(), ad3 = pl ? anim_data_3rd(pl) : 0, ad1 = anim_data_1st(), mgr = rds32(seq + 0x40);
    if (!pl || !mgr || (mgr != (ad3 ? AD_MGR(ad3) : 0) && mgr != (ad1 ? AD_MGR(ad1) : 0))) return state;
    uint32_t view = player_in_1st() ? ad1 : ad3;
    return view && ac_get(AD_SEQ(view, 4), NULL) ? 2 : state;
}

// ---- bFixWeaponParentSwitch and bEaseWeaponHolster (with blend smoothing): the Weapon node changes parent at an
// equip's Attach key (holster to right hand) and an unequip's Detach key, and its track in the KF switches space
// there too, but the two rarely agree to the frame: the weapon flies off for a frame or two, or (a track that switches
// a key late) flashes in front of the body. In the blend of the Weapon node (NiBlendTransformInterpolator::Update,
// 0xa41110), an equip or unequip track is held on its own side of the switch for as long as the node has the parent
// the track hasn't reached yet (a track's switch: its key at the text key, or a later key within a frame that jumps
// four times as far). Animations that hold the weapon in the hand (a weapon type's groups but equip, unequip and
// holster) are left out of the blend while the node is not on the hand (a holstered rifle pulled out by an armed run
// on a switch to the third person view). bEaseWeaponHolster: at the Detach, the weapon moves from where the hand let
// it go into its holster over 0.15 s instead of jumping there.
#define HOLSTER_EASE 0.15f
typedef struct {
    uint32_t seq, interp;
    int8_t state;   // 0 not looked at, 1 has a switch, -1 none
    uint8_t to_hand;
    float last_old, sw;
} WSwitch;
#define NWSW 1024
static WSwitch wsw[NWSW];
static pthread_mutex_t wsw_lock = PTHREAD_MUTEX_INITIALIZER;
static int wps_groups(int *eq, int *uneq, int *hol) {
    static int e = -2, u, h;
    if (e == -2) groups_init(), e = group_named("Equip"), u = group_named("Unequip"), h = group_named("Holster");
    *eq = e, *uneq = u, *hol = h;
    return e >= 0 && u >= 0;
}
static uint32_t weapon_name, hand_name;   // NiFixedString handles: one per text
static int is_weapon_node(uint32_t node) {
    uint32_t n = node ? rds32(node + 8) : 0;
    if (!n) return 0;
    if (weapon_name) return n == weapon_name;
    const char *s = gp(n);
    if (s && !strcmp(s, "Weapon")) {
        weapon_name = n;
        return 1;
    }
    return 0;
}
static int on_right_hand(uint32_t node) {
    int d = 0;
    for (uint32_t p = rds32(node + 0x18); p && d < 16; p = rds32(p + 0x18), d++) {
        uint32_t n = rds32(p + 8);
        if (hand_name ? n == hand_name : (n && gp(n) && !strcmp(gp(n), "Bip01 R Hand") && (hand_name = n))) return 1;
    }
    return 0;
}
// the first Attach / Detach line of a text key: 1 attach, 0 detach, -1 none
static int switch_key(const char *t) {
    while (t && *t) {
        while (*t == '\r' || *t == '\n')
            t++;
        if (!strncasecmp(t, "Attach", 6)) return 1;
        if (!strncasecmp(t, "Detach", 6)) return 0;
        t += strcspn(t, "\r\n");
    }
    return -1;
}
static float q_step(uint32_t a, uint32_t b) {   // the angle between two rotation keys' quaternions (w x y z at +4)
    float d = 0;
    for (int i = 0; i < 4; i++)
        d += rdsf(a + 4 + 4 * i) * rdsf(b + 4 + 4 * i);
    d = fabsf(d);
    return 2 * acosf(d > 1 ? 1 : d);
}
static float p_step(uint32_t a, uint32_t b) {
    float x = rdsf(a + 4) - rdsf(b + 4), y = rdsf(a + 8) - rdsf(b + 8), z = rdsf(a + 12) - rdsf(b + 12);
    return sqrtf(x * x + y * y + z * z);
}
// one track's switch (keys of size `size` from `keys`): updates *last_old and *sw
static void track_switch(uint32_t keys, unsigned n, unsigned size, int rot, float tk, float *last_old, float *sw) {
    unsigned at = 0, largest = 0;
    float big = -1;
    for (unsigned i = 1; i < n; i++) {
        float kt = rdsf(keys + size * i);
        if (kt < tk - 1e-3f) continue;
        if (kt > tk + 1.0f / 30 + 2e-3f) break;
        if (!at && kt <= tk + 1e-3f) at = i;
        uint32_t a = keys + size * i, b = keys + size * (i - 1);
        float st = rot ? q_step(a, b) : p_step(a, b);
        if (st > big) largest = i, big = st;
    }
    if (!at) return;
    uint32_t a = keys + size * at, b = keys + size * (at - 1);
    unsigned k = largest != at && big > 4 * (rot ? q_step(a, b) : p_step(a, b)) ? largest : at;
    float lo = rdsf(keys + size * (k - 1)), s = rdsf(keys + size * k);
    if (lo < *last_old) *last_old = lo;
    if (s > *sw) *sw = s;
}
static WSwitch wps_switch(uint32_t seq, uint32_t interp) {
    uint32_t h = ((seq * 2654435761u) ^ (interp * 40503u)) % NWSW;
    pthread_mutex_lock(&wsw_lock);
    WSwitch w = wsw[h];
    pthread_mutex_unlock(&wsw_lock);
    if (w.seq == seq && w.interp == interp && w.state) return w;
    w = (WSwitch){seq, interp, -1, 0, 0, 0};
    uint32_t arr, d = transform_data(interp);
    int n = kf_keys(seq, &arr), to = -1;
    float tk = 0;
    for (int i = 0; i < n && to < 0; i++)
        if ((to = switch_key(gp(rds32(arr + 8 * i + 4)))) >= 0) tk = rdsf(arr + 8 * i);
    if (to >= 0 && d) {
        float lo = INFINITY, sw = -INFINITY;
        unsigned np = rds16(d + 0xa), nr = rds16(d + 8);
        if (np && rds8(d + 0x1d) && rds32(d + 0x24) >= 0x10000) track_switch(rds32(d + 0x24), np, rds8(d + 0x1d), 0, tk, &lo, &sw);
        if (nr && rds8(d + 0x1c) && rds32(d + 0x20) >= 0x10000 && rds32(d + 0x10) != 4)   // not Euler
            track_switch(rds32(d + 0x20), nr, rds8(d + 0x1c), 1, tk, &lo, &sw);
        if (lo != INFINITY) {
            w.state = 1, w.to_hand = (uint8_t)to, w.last_old = lo, w.sw = sw;
            static int n;
            if (n++ < 10)
                fix_trace("WeaponParentSwitch", "%s: %s key at %.3f, the Weapon track switches between %.3f and %.3f", SEQ_NAME(seq),
                          to ? "Attach" : "Detach", tk, lo, sw);
        }
    }
    pthread_mutex_lock(&wsw_lock);
    wsw[h] = w;
    pthread_mutex_unlock(&wsw_lock);
    return w;
}
// per-update: items left out (their ease spinners, put back after the update)
static __thread struct {
    uint32_t b;
    int n;
    uint8_t idx[8];
    float spin[8];
} wps_out;
static int wps_on(void) {
    return FIX_ON("bFixWeaponParentSwitch") && blend_on();
}
// before the update
void fme_knvse_wps_pre(uint32_t b, uint32_t target) {
    wps_out.b = 0;
    if (!is_weapon_node(target) || !wps_on()) return;
    int eq, uneq, hol;
    if (!wps_groups(&eq, &uneq, &hol)) return;
    int hand = on_right_hand(target), has_parent = rds32(target + 0x18) != 0, mc = rds8(b + 0xc) & 1;
    unsigned size = BL_SIZE(b), single = rds8(b + 0xf);
    wps_out.b = b, wps_out.n = 0;
    for (unsigned i = 0; i < size; i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        uint32_t seq = interp ? seq_map_get(interp) : 0;
        unsigned g = seq ? SEQ_GROUP(seq) : 0xffff;
        if (g == 0xffff) continue;
        int base = (int)(g & 0xff), handtype = (int)((g >> 8) & 0xf);
        if (base == eq || base == uneq) {
            if (!mc) continue;
            WSwitch w = wps_switch(seq, interp);
            if (w.state != 1) continue;
            float t = rdsf(it + 0x14), t2 = hand != w.to_hand ? fminf(t, w.last_old) : fmaxf(t, w.sw);
            if (t2 != t) {
                wrsf(it + 0x14, t2);
                if (BL_COUNT(b) == 1 && i == single) wrsf(b + 0x20, t2);
            }
        } else if (handtype && base != hol && !hand && has_parent && wps_out.n < 8 && rdsf(it + 0x10) != 0) {
            wps_out.idx[wps_out.n] = (uint8_t)i, wps_out.spin[wps_out.n++] = rdsf(it + 0x10);
            wrsf(it + 0x10, 0);
        }
    }
    if (wps_out.n) wrs8(b + 0xc, rds8(b + 0xc) | 0x10);   // normalized weights to be worked out again
}
// bEaseWeaponHolster's state per Weapon node
typedef struct {
    uint32_t node, parent;
    int on_hand, easing;
    float elapsed, last_time, toff[3], roff[4], last_t[3], last_r[4];
} Holster;
static Holster holsters[32];
static pthread_mutex_t hol_lock = PTHREAD_MUTEX_INITIALIZER;
static void qmul(const float *a, const float *b, float *o) {   // w x y z
    float r[4] = {a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
                  a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1], a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]};
    memcpy(o, r, sizeof r);
}
static void qnorm(float *q) {
    float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 0)
        for (int i = 0; i < 4; i++)
            q[i] /= l;
}
static void m2q(const float m[3][3], float *q) {   // Shoemake: rotation matrix to quaternion
    float tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0) {
        float r = sqrtf(tr + 1);
        q[0] = 0.5f * r, r = 0.5f / r;
        q[1] = (m[2][1] - m[1][2]) * r, q[2] = (m[0][2] - m[2][0]) * r, q[3] = (m[1][0] - m[0][1]) * r;
    } else {
        int i = 0;
        if (m[1][1] > m[0][0]) i = 1;
        if (m[2][2] > m[i][i]) i = 2;
        int j = (i + 1) % 3, k = (j + 1) % 3;
        float r = sqrtf(m[i][i] - m[j][j] - m[k][k] + 1);
        q[1 + i] = 0.5f * r, r = 0.5f / r;
        q[0] = (m[k][j] - m[j][k]) * r;
        q[1 + j] = (m[j][i] + m[i][j]) * r;
        q[1 + k] = (m[k][i] + m[i][k]) * r;
    }
}
static void world_of(uint32_t node, float m[3][3], float *t, float *s) {   // NiAVObject world: rotate +0x68, translate +0x8c, scale +0x98
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            m[r][c] = rdsf(node + 0x68 + 4 * (3 * r + c));
    for (int i = 0; i < 3; i++)
        t[i] = rdsf(node + 0x8c + 4 * i);
    *s = rdsf(node + 0x98);
}
static int has_detach_item(uint32_t b) {
    int eq, uneq, hol;
    wps_groups(&eq, &uneq, &hol);
    for (unsigned i = 0; i < BL_SIZE(b); i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it), seq = interp ? seq_map_get(interp) : 0;
        if (!seq || SEQ_GROUP(seq) == 0xffff || (int)(SEQ_GROUP(seq) & 0xff) != uneq) continue;
        WSwitch w = wps_switch(seq, interp);
        if (w.state == 1 && !w.to_hand) return 1;
    }
    return 0;
}
// ---- bFixWeaponHandBlend (with blend smoothing): the Weapon node is a child of the right hand, so a blend of two
// animations mixes where each puts it relative to that hand. An animation that holds the weapon with the left hand
// counter-animates the Weapon track against the right hand; mixed with one that doesn't, the weapon floats off both
// hands. Here each animation is looked at once (sampled over its keys): does it keep the weapon still relative to the
// right hand, to the left hand? The "weaponSpace: right|left|body|auto|off" text keys say it instead, from their time
// on. When every animation in a blend of the Weapon node keeps it on the right hand, or none holds it with the left
// hand only, nothing changes. Otherwise the weapon is blended relative to the left hand if they all keep it there,
// else relative to the hands' closest common ancestor (the body), and put back under the right hand from where this pass has put the arms (the arms blend before
// the Weapon node in the same pass). An "off" animation's share is blended as the game does. The change is applied as
// the difference between that blend and the game's, so blend smoothing's weights stay in it.
#define WHB_CHAIN 8
#define WHB_SAMPLES 16
typedef struct {
    float q[4], t[3], s;   // rotation w x y z, translation, scale
} Xf;
static int interp_value(uint32_t interp, float t, uint32_t target, float *T, float *R, float *S);
static void qrot(const float *q, const float *v, float *o) {
    float u[4] = {0, v[0], v[1], v[2]}, c[4] = {q[0], -q[1], -q[2], -q[3]}, a[4], b[4];
    qmul(q, u, a);
    qmul(a, c, b);
    o[0] = b[1], o[1] = b[2], o[2] = b[3];
}
static Xf xmul(const Xf *a, const Xf *b) {
    Xf r;
    float v[3];
    qmul(a->q, b->q, r.q);
    qnorm(r.q);
    qrot(a->q, b->t, v);
    for (int i = 0; i < 3; i++)
        r.t[i] = a->t[i] + a->s * v[i];
    r.s = a->s * b->s;
    return r;
}
static Xf xinv(const Xf *a) {
    Xf r;
    float v[3];
    r.q[0] = a->q[0], r.q[1] = -a->q[1], r.q[2] = -a->q[2], r.q[3] = -a->q[3];
    r.s = a->s != 0 ? 1 / a->s : 1;
    qrot(r.q, a->t, v);
    for (int i = 0; i < 3; i++)
        r.t[i] = -r.s * v[i];
    return r;
}
static Xf node_local(uint32_t node) {   // NiAVObject local: rotate +0x34, translate +0x58, scale +0x64
    Xf x;
    float m[3][3];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            m[r][c] = rdsf(node + 0x34 + 4 * (3 * r + c));
    m2q(m, x.q);
    if (!(isfinite(x.q[0]) && isfinite(x.q[1]) && isfinite(x.q[2]) && isfinite(x.q[3]))) x.q[0] = 1, x.q[1] = x.q[2] = x.q[3] = 0;
    qnorm(x.q);
    for (int i = 0; i < 3; i++)
        x.t[i] = rdsf(node + 0x58 + 4 * i);
    x.s = rdsf(node + 0x64);
    if (!(x.s > 0)) x.s = 1;
    return x;
}
// the arms from below their common ancestor: right down to the Weapon node's parent, left down to the left hand
typedef struct {
    uint32_t weapon, parent;
    int ok, nr, nl;
    uint32_t r[WHB_CHAIN], l[WHB_CHAIN];
} HChains;
static HChains hchains[32];
static pthread_mutex_t whb_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t lhand_slot;   // a NiFixedString "Bip01 L Hand", kept
static int chain_up(uint32_t from, uint32_t anc, uint32_t *out) {   // top first; 0 if anc isn't above within reach
    uint32_t tmp[WHB_CHAIN];
    int n = 0;
    for (uint32_t q = from; q != anc; q = rds32(q + 0x18)) {
        if (!q || n == WHB_CHAIN) return 0;
        tmp[n++] = q;
    }
    for (int i = 0; i < n; i++)
        out[i] = tmp[n - 1 - i];
    return n;
}
static int hand_chains(uint32_t weapon, HChains *out) {
    uint32_t parent = rds32(weapon + 0x18);
    pthread_mutex_lock(&whb_lock);
    HChains *h = NULL;
    for (int i = 0; i < 32 && !h; i++)
        if (hchains[i].weapon == weapon) h = &hchains[i];
    if (!h || h->parent != parent) {
        if (!h) {
            static int next;
            h = &hchains[next++ % 32];
        }
        *h = (HChains){.weapon = weapon, .parent = parent};
        if (!lhand_slot) {
            uint32_t s = gcalloc(1, 4);
            fixed_string_set(s, "Bip01 L Hand");
            lhand_slot = s;
        }
        if (parent && on_right_hand(weapon) && rds32(lhand_slot)) {
            uint32_t a = rds32(parent + 0x18), lh = 0;
            for (int d = 0; a && d < 12 && !lh; d++) {   // up to the skeleton's root, Bip01
                uint32_t slot = lhand_slot, an = rds32(a + 8);
                if ((lh = fx->call_this(rds32(rds32(a) + 0x9c), a, 1, &slot))) break;
                if (an >= 0x10000 && !strcmp(gp(an), "Bip01")) break;
                a = rds32(a + 0x18);
            }
            if (lh) {
                h->nr = chain_up(parent, a, h->r);
                h->nl = chain_up(lh, a, h->l);
                h->ok = h->nr > 0 && h->nl > 0;
            }
        }
    }
    *out = *h;
    pthread_mutex_unlock(&whb_lock);
    return out->ok;
}
// a chain's transform below the ancestor: a sequence's keys at a time where it moves a bone, else the bone as it is
static Xf chain_xf(const uint32_t *nodes, int n, uint32_t seq, float t) {
    Xf x = {{1, 0, 0, 0}, {0, 0, 0}, 1};
    for (int i = 0; i < n; i++) {
        Xf l = node_local(nodes[i]);
        uint32_t blk = seq ? seq_block_named(seq, rds32(nodes[i] + 8)) : 0;
        float T[3], R[4], S;
        if (blk && interp_value(rds32(blk), t, nodes[i], T, R, &S)) {
            if (T[0] != -INFINITY) memcpy(l.t, T, sizeof T);
            if (R[1] != -INFINITY) memcpy(l.q, R, sizeof R), qnorm(l.q);
        }
        x = xmul(&x, &l);
    }
    return x;
}
enum { WS_AUTO, WS_RIGHT, WS_LEFT, WS_BODY, WS_OFF };
typedef struct {
    uint32_t seq, interp;
    uint8_t state, right, left, nkeys;   // state: 1 measured
    float kt[8];
    uint8_t km[8];
} HSeq;
#define NHSEQ 512
static HSeq hseqs[NHSEQ];
static float rot_angle(const float *a, const float *b) {
    float d = fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
    return 2 * acosf(d > 1 ? 1 : d);
}
// bWeaponHandBlendDebugLog: each animation measured, the hand that holds the weapon over which part of it (seconds;
// both: the hands move together)
static const char *whb_mode_name(int m, const HSeq *h) {
    if (m == WS_AUTO) m = h->right ? (h->left ? -3 : WS_RIGHT) : h->left ? WS_LEFT : WS_BODY;
    return m == -3 ? "both hands" : m == WS_RIGHT ? "right hand" : m == WS_LEFT ? "left hand" : m == WS_OFF ? "off" : "body";
}
static void whb_debug_log(const HSeq *h, float begin, float end) {
    char b[600];
    int o = 0, m = WS_AUTO;
    float from = begin;
    for (int i = 0; i <= h->nkeys && o < (int)sizeof b - 80; i++) {
        float to = i < h->nkeys ? h->kt[i] : end;
        if (to < from) to = from;
        if (to > from || i == h->nkeys)
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.2f-%.2f", o ? ", " : "", whb_mode_name(m, h), from - begin, to - begin);
        if (i < h->nkeys) m = h->km[i], from = to;
    }
    klog("Weapon hands: %s (%.2f s): %s", SEQ_NAME(h->seq) ? SEQ_NAME(h->seq) : "?", end - begin, b);
}
static HSeq hseq_get(uint32_t seq, uint32_t interp, uint32_t weapon, const HChains *hc) {
    uint32_t k = seq ^ (interp * 0x9e3779b1u);
    k ^= k >> 15, k *= 0x85ebca77u, k ^= k >> 13;
    k %= NHSEQ;
    HSeq h;
    pthread_mutex_lock(&whb_lock);
    for (int p = 0; p < 4; p++) {
        h = hseqs[(k + p) % NHSEQ];
        if (h.seq == seq && h.interp == interp && h.state) {
            pthread_mutex_unlock(&whb_lock);
            return h;
        }
    }
    pthread_mutex_unlock(&whb_lock);
    h = (HSeq){.seq = seq, .interp = interp, .state = 1, .right = 1};
    uint32_t arr;
    int n = kf_keys(seq, &arr);
    for (int i = 0; i < n && h.nkeys < 8; i++) {
        const char *s = gp(rds32(arr + 8 * i + 4));
        for (const char *l = s; l && *l; l += strcspn(l, "\r\n"), l += strspn(l, "\r\n")) {
            if (strncasecmp(l, "weaponSpace:", 12)) continue;
            const char *v = l + 12;
            v += strspn(v, " \t");
            int m = !strncasecmp(v, "right", 5) ? WS_RIGHT : !strncasecmp(v, "left", 4) ? WS_LEFT : !strncasecmp(v, "body", 4) ? WS_BODY
                  : !strncasecmp(v, "off", 3) ? WS_OFF : WS_AUTO;
            h.kt[h.nkeys] = rdsf(arr + 8 * i), h.km[h.nkeys++] = (uint8_t)m;
            break;
        }
    }
    // how far the weapon moves relative to each hand over the keys
    float begin = rdsf(seq + 0x2c), end = rdsf(seq + 0x30);
    if (!(end > begin)) end = begin;
    Xf r0, l0;
    float dr = 0, dl = 0, ar = 0, al = 0, reach = 0;
    int got = 0;
    for (int i = 0; i < WHB_SAMPLES; i++) {
        float t = begin + (end - begin) * (float)i / (WHB_SAMPLES - 1);
        Xf w;
        float S;
        if (!interp_value(interp, t, weapon, w.t, w.q, &S) || w.t[0] == -INFINITY || w.q[1] == -INFINITY) continue;
        qnorm(w.q);
        w.s = 1;
        Xf rc = chain_xf(hc->r, hc->nr, seq, t), lc = chain_xf(hc->l, hc->nl, seq, t), body = xmul(&rc, &w), li = xinv(&lc),
           rel = xmul(&li, &body);
        if (!got++) r0 = w, l0 = rel;
        float d1 = 0, d2 = 0;
        for (int a = 0; a < 3; a++)
            d1 += (w.t[a] - r0.t[a]) * (w.t[a] - r0.t[a]), d2 += (rel.t[a] - l0.t[a]) * (rel.t[a] - l0.t[a]);
        dr = fmaxf(dr, sqrtf(d1)), dl = fmaxf(dl, sqrtf(d2));
        ar = fmaxf(ar, rot_angle(w.q, r0.q)), al = fmaxf(al, rot_angle(rel.q, l0.q));
        reach = fmaxf(reach, sqrtf(rel.t[0] * rel.t[0] + rel.t[1] * rel.t[1] + rel.t[2] * rel.t[2]));
    }
    if (got) {
        h.right = dr < 1.5f && ar < 0.1f;
        h.left = dl < 3.0f && al < 0.2f && reach < 60;
    }
    static int tr;
    if (tr++ < 40)
        fix_trace("WeaponHandBlend", "%s (%08X %08X): weapon moves %.1f / %.2f rad on the right hand, %.1f / %.2f on the left (%.0f away)%s%s", SEQ_NAME(seq), seq, interp,
                  dr, ar, dl, al, reach, h.right ? ", right" : "", h.left ? ", left" : "");
    if (FIX_ON("bWeaponHandBlendDebugLog")) whb_debug_log(&h, begin, end);
    pthread_mutex_lock(&whb_lock);
    static uint8_t turn;
    int at = -1;
    for (int p = 0; p < 4 && at < 0; p++)
        if (!hseqs[(k + p) % NHSEQ].state) at = (int)((k + p) % NHSEQ);
    hseqs[at >= 0 ? at : (int)((k + turn++ % 4) % NHSEQ)] = h;
    pthread_mutex_unlock(&whb_lock);
    return h;
}
static int hseq_mode(const HSeq *h, float t) {
    int m = WS_AUTO;
    for (int i = 0; i < h->nkeys; i++)
        if (h->kt[i] <= t + 1e-4f) m = h->km[i];
    if (m == WS_AUTO) return h->right ? (h->left ? -3 : WS_RIGHT) : h->left ? WS_LEFT : WS_BODY;   // -3: both
    return m;
}
static void qacc(float *acc, const float *q, float w) {   // a weighted quaternion sum, each in the first one's hemisphere
    float d = acc[0] * q[0] + acc[1] * q[1] + acc[2] * q[2] + acc[3] * q[3], sg = d < 0 ? -1.0f : 1.0f;
    for (int i = 0; i < 4; i++)
        acc[i] += sg * w * q[i];
}
// bKeepLeftHandOnWeapon: when the weapon stays under the right hand and animations in its blend also hold it with the
// left, each arm bone blends on its own and the left hand slides off the weapon between two poses that both hold it.
// Where the hand should be is the blend of where those animations put it relative to the weapon; the upper arm and
// forearm are turned (two-bone IK) to bring it there, and the hand is turned to match, by the share of the blend that
// holds the weapon with the left hand. The arms blend before the Weapon node in a pass and their world transforms are
// worked out after, so their local transforms are changed here. A bone that still has what was written last time was
// not blended since (bone LOD): it gets its blended value back first, so the correction doesn't add to itself.
typedef struct {
    uint32_t it, seq;
    float t, w;
    int mode;
} WItem;
typedef struct {
    uint32_t weapon, bone[3];
    float wrote[3][9], before[3][9];
    int applied;
} ArmReach;
static ArmReach reaches[16];
static void q2m(const float *q, float m[9]) {
    float w = q[0], x = q[1], y = q[2], z = q[3];
    m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - w * z), m[2] = 2 * (x * z + w * y);
    m[3] = 2 * (x * y + w * z), m[4] = 1 - 2 * (x * x + z * z), m[5] = 2 * (y * z - w * x);
    m[6] = 2 * (x * z - w * y), m[7] = 2 * (y * z + w * x), m[8] = 1 - 2 * (x * x + y * y);
}
static void axis_angle(const float *axis, float ang, float *q) {
    float s = sinf(ang / 2);
    q[0] = cosf(ang / 2), q[1] = axis[0] * s, q[2] = axis[1] * s, q[3] = axis[2] * s;
}
static float v_len(const float *v) { return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
static void v_sub(const float *a, const float *b, float *o) { o[0] = a[0] - b[0], o[1] = a[1] - b[1], o[2] = a[2] - b[2]; }
static float v_dotn(const float *a, const float *b) {   // the cosine between two vectors, clamped
    float la = v_len(a), lb = v_len(b);
    if (!(la > 1e-6f && lb > 1e-6f)) return 1;
    float d = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    return d > 1 ? 1 : d < -1 ? -1 : d;
}
static int v_cross_n(const float *a, const float *b, float *o) {
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
    float l = v_len(o);
    if (!(l > 1e-6f)) return 0;
    o[0] /= l, o[1] /= l, o[2] /= l;
    return 1;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static void keep_left_hand(uint32_t weapon, const HChains *hc, const WItem *a, int n, const float *VT, const float *VR) {
    if (!FIX_ON("bKeepLeftHandOnWeapon") || n < 2) return;
    // the upper arm, forearm and hand: the last three of the left chain, by name
    if (hc->nl < 4) return;
    int ui = hc->nl - 3;
    static const char *names[3] = {"Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 L Hand"};
    for (int k = 0; k < 3; k++) {
        uint32_t nm = rds32(hc->l[ui + k] + 8);
        if (nm < 0x10000 || strcmp(gp(nm), names[k])) return;
    }
    pthread_mutex_lock(&whb_lock);
    ArmReach *ar = NULL;
    for (int i = 0; i < 16 && !ar; i++)
        if (reaches[i].weapon == weapon) ar = &reaches[i];
    if (!ar) {
        static int next;
        ar = &reaches[next++ % 16];
        *ar = (ArmReach){.weapon = weapon};
    }
    if (ar->applied)   // not blended since what was written: the blended value back
        for (int k = 0; k < 3; k++) {
            uint32_t node = hc->l[ui + k];
            float cur[9];
            for (int j = 0; j < 9; j++)
                cur[j] = rdsf(node + 0x34 + 4 * j);
            if (ar->bone[k] == node && !memcmp(cur, ar->wrote[k], sizeof cur))
                for (int j = 0; j < 9; j++)
                    wrsf(node + 0x34 + 4 * j, ar->before[k][j]);
        }
    ar->applied = 0;
    pthread_mutex_unlock(&whb_lock);
    // where the holding animations put the left hand relative to the weapon, blended
    float ht[3] = {0}, hq[4] = {0}, hold = 0, all = 0;
    for (int i = 0; i < n; i++) {
        if (a[i].mode == WS_OFF) continue;
        all += a[i].w;
        if (a[i].mode != -3) continue;   // holds it with both hands
        Xf w;
        float S;
        if (!interp_value(rds32(a[i].it), a[i].t, weapon, w.t, w.q, &S) || w.t[0] == -INFINITY || w.q[1] == -INFINITY) return;
        qnorm(w.q);
        w.s = 1;
        Xf rc = chain_xf(hc->r, hc->nr, a[i].seq, a[i].t), lc = chain_xf(hc->l, hc->nl, a[i].seq, a[i].t), body = xmul(&rc, &w),
           bi = xinv(&body), rel = xmul(&bi, &lc);   // the left hand in weapon space
        if (!hold) memcpy(hq, rel.q, sizeof hq);
        else qacc(hq, rel.q, a[i].w);
        if (!hold)
            for (int k = 0; k < 4; k++)
                hq[k] *= a[i].w;
        for (int k = 0; k < 3; k++)
            ht[k] += a[i].w * rel.t[k];
        hold += a[i].w;
    }
    if (!(hold > 0) || !(all > 0)) return;
    float share = hold / all;
    Xf hw = {{hq[0], hq[1], hq[2], hq[3]}, {ht[0] / hold, ht[1] / hold, ht[2] / hold}, 1};
    qnorm(hw.q);
    Xf wv = {{VR[0], VR[1], VR[2], VR[3]}, {VT[0], VT[1], VT[2]}, 1};
    qnorm(wv.q);
    Xf rcur = chain_xf(hc->r, hc->nr, 0, 0), wb = xmul(&rcur, &wv), target = xmul(&wb, &hw);
    // the arm as it is: globals below the common ancestor
    Xf g[WHB_CHAIN];
    Xf acc = {{1, 0, 0, 0}, {0, 0, 0}, 1};
    for (int k = 0; k < hc->nl; k++) {
        Xf l = node_local(hc->l[k]);
        acc = xmul(&acc, &l);
        g[k] = acc;
    }
    Xf U = g[ui], F = g[ui + 1], H = g[ui + 2];
    float err[3];
    v_sub(target.t, H.t, err);
    float e = v_len(err);
    if (!(e > 0.05f) || e > 40) return;   // on it already, or too far to be the same hold
    // the target, by the share that holds it
    float T[3];
    for (int k = 0; k < 3; k++)
        T[k] = H.t[k] + err[k] * share;
    float ab[3], cb[3], ac[3], at[3], ba[3];
    v_sub(F.t, U.t, ab), v_sub(H.t, F.t, cb), v_sub(H.t, U.t, ac), v_sub(T, U.t, at), v_sub(U.t, F.t, ba);
    float lab = v_len(ab), lcb = v_len(cb), lat = clampf(v_len(at), 0.01f, lab + lcb - 0.01f);
    if (!(lab > 0.1f && lcb > 0.1f)) return;
    float ac_ab0 = acosf(v_dotn(ac, ab)), ba_bc0 = acosf(v_dotn(ba, cb)), ac_at0 = acosf(v_dotn(ac, at));
    float ac_ab1 = acosf(clampf((lcb * lcb - lab * lab - lat * lat) / (-2 * lab * lat), -1, 1));
    float ba_bc1 = acosf(clampf((lat * lat - lab * lab - lcb * lcb) / (-2 * lab * lcb), -1, 1));
    float ax0[3], ax1[3], r0[4], r1[4], r2[4] = {1, 0, 0, 0};
    if (!v_cross_n(ac, ab, ax0)) return;   // a straight arm: no plane to bend in
    axis_angle(ax0, ac_ab1 - ac_ab0, r0);
    axis_angle(ax0, ba_bc1 - ba_bc0, r1);
    if (v_cross_n(ac, at, ax1)) axis_angle(ax1, ac_at0, r2);
    // new globals: the upper arm by r0 then r2 about its joint; the forearm also by r1 about its own; the hand turned
    // toward the target's rotation by the share
    float t0[4], u2[4], f2[4], f1[4];
    qmul(r0, r2, t0);
    qmul(t0, U.q, u2);
    qmul(r1, F.q, f1);
    qmul(t0, f1, f2);
    qnorm(u2), qnorm(f2);
    float hq2[4], d = H.q[0] * target.q[0] + H.q[1] * target.q[1] + H.q[2] * target.q[2] + H.q[3] * target.q[3];
    for (int k = 0; k < 4; k++)
        hq2[k] = H.q[k] + ((d < 0 ? -target.q[k] : target.q[k]) - H.q[k]) * share;
    qnorm(hq2);
    // back to locals: the upper arm's parent is the chain node above it, if any
    float pq[4] = {1, 0, 0, 0};
    if (ui > 0) memcpy(pq, g[ui - 1].q, sizeof pq);
    float lq[3][4], inv[4];
    inv[0] = pq[0], inv[1] = -pq[1], inv[2] = -pq[2], inv[3] = -pq[3];
    qmul(inv, u2, lq[0]);
    inv[0] = u2[0], inv[1] = -u2[1], inv[2] = -u2[2], inv[3] = -u2[3];
    qmul(inv, f2, lq[1]);
    inv[0] = f2[0], inv[1] = -f2[1], inv[2] = -f2[2], inv[3] = -f2[3];
    qmul(inv, hq2, lq[2]);
    for (int k = 0; k < 3; k++) {
        qnorm(lq[k]);
        for (int j = 0; j < 4; j++)
            if (!isfinite(lq[k][j])) return;
    }
    pthread_mutex_lock(&whb_lock);
    for (int k = 0; k < 3; k++) {
        uint32_t node = hc->l[ui + k];
        ar->bone[k] = node;
        for (int j = 0; j < 9; j++)
            ar->before[k][j] = rdsf(node + 0x34 + 4 * j);
        q2m(lq[k], ar->wrote[k]);
        for (int j = 0; j < 9; j++)
            wrsf(node + 0x34 + 4 * j, ar->wrote[k][j]);
    }
    ar->applied = 1;
    pthread_mutex_unlock(&whb_lock);
    static int tr;
    if (tr++ < 12) {
        Xf c2 = {{1, 0, 0, 0}, {0, 0, 0}, 1};
        for (int k = 0; k < hc->nl; k++) {
            Xf l = node_local(hc->l[k]);
            c2 = xmul(&c2, &l);
        }
        float r[3];
        v_sub(T, c2.t, r);
        fix_trace("KeepLeftHandOnWeapon", "weapon %08X: left hand %.2f off the weapon, moved %.0f%% toward it (%.2f from where it was sent)", weapon, e,
                  share * 100, v_len(r));
    }
}
// after the Weapon node's blend: -1, or 1 when the value was written
static int whb_post(uint32_t b, uint32_t target, uint32_t value, float time) {
    if (!value || !FIX_ON("bFixWeaponHandBlend") || !blend_on()) return -1;
    unsigned size = BL_SIZE(b);
    if (BL_COUNT(b) < 2 || size > 64) return -1;
    float VT[3], VR[4];
    for (int i = 0; i < 3; i++)
        VT[i] = rdsf(value + 4 * i);
    for (int i = 0; i < 4; i++)
        VR[i] = rdsf(value + 0xc + 4 * i);
    if (VT[0] == -INFINITY || VR[1] == -INFINITY) return -1;
    HChains hc;
    if (!hand_chains(target, &hc)) return -1;
    int mc = rds8(b + 0xc) & 1, n = 0, all_right = 1, all_left = 1, handoff = 0, eq, uneq, hol;
    wps_groups(&eq, &uneq, &hol);
    WItem a[16];
    for (unsigned i = 0; i < size && n < 16; i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        float w = rdsf(it + 8);
        if (!interp || !(w > 0)) continue;
        uint32_t seq = seq_map_get(interp), blk = seq ? seq_block_named(seq, rds32(target + 8)) : 0;
        if (!blk || rds32(blk) != interp) return -1;   // not a sequence known to own this item: nothing is called through it
        float t = mc ? rdsf(it + 0x14) : time;
        unsigned g = SEQ_GROUP(seq);
        int m, h_forced = 0;
        if (g != 0xffff && ((int)(g & 0xff) == eq || (int)(g & 0xff) == uneq)) {
            m = WS_OFF;   // the weapon changes parent: bFixWeaponParentSwitch's
        } else {
            HSeq h = hseq_get(seq, interp, target, &hc);
            m = hseq_mode(&h, t);
            for (int q = 0; q < h.nkeys; q++)
                if (h.kt[q] <= t + 1e-4f && h.km[q] != WS_AUTO) h_forced = 1;
        }
        if (m != WS_OFF) {
            if (m != WS_RIGHT && m != -3) all_right = 0;
            if (m != WS_LEFT && m != -3) all_left = 0;
            if (m == WS_LEFT || m == WS_BODY && h_forced) handoff = 1;
        }
        a[n].it = it, a[n].seq = seq, a[n].t = t, a[n].w = w, a[n++].mode = m;
    }
    // the right hand's blend stands unless one of them holds it with the left hand only (or a text key says body)
    if (n < 2 || all_right || !all_left && !handoff) {
        keep_left_hand(target, &hc, a, n, VT, VR);
        return -1;
    }
    int left = all_left;
    Xf rcur = chain_xf(hc.r, hc.nr, 0, 0), lcur = chain_xf(hc.l, hc.nl, 0, 0), space = left ? lcur : (Xf){{1, 0, 0, 0}, {0, 0, 0}, 1},
       space_inv = xinv(&space);
    float rt[3] = {0}, rq[4] = {0}, gt[3] = {0}, gq[4] = {0}, wsum = 0;
    for (int i = 0; i < n; i++) {
        Xf w;
        float S;
        if (!interp_value(rds32(a[i].it), a[i].t, target, w.t, w.q, &S) || w.t[0] == -INFINITY || w.q[1] == -INFINITY) return -1;
        qnorm(w.q);
        w.s = 1;
        Xf body, rel;
        if (a[i].mode == WS_OFF) {
            body = xmul(&rcur, &w);
        } else {
            Xf rc = chain_xf(hc.r, hc.nr, a[i].seq, a[i].t);
            body = xmul(&rc, &w);
            if (left) {
                Xf lc = chain_xf(hc.l, hc.nl, a[i].seq, a[i].t), li = xinv(&lc);
                body = xmul(&li, &body);
                rel = body;
                goto have;
            }
        }
        rel = xmul(&space_inv, &body);
    have:
        if (!wsum) memcpy(gq, w.q, sizeof gq), memcpy(rq, rel.q, sizeof rq);
        else qacc(gq, w.q, a[i].w), qacc(rq, rel.q, a[i].w);
        if (!wsum)
            for (int k = 0; k < 4; k++)
                gq[k] *= a[i].w, rq[k] *= a[i].w;
        for (int k = 0; k < 3; k++)
            gt[k] += a[i].w * w.t[k], rt[k] += a[i].w * rel.t[k];
        wsum += a[i].w;
    }
    if (!(wsum > 0)) return -1;
    Xf rel = {{rq[0], rq[1], rq[2], rq[3]}, {rt[0] / wsum, rt[1] / wsum, rt[2] / wsum}, 1}, game = {{gq[0], gq[1], gq[2], gq[3]}, {gt[0] / wsum, gt[1] / wsum, gt[2] / wsum}, 1};
    qnorm(rel.q), qnorm(game.q);
    Xf ri = xinv(&rcur), tmp = xmul(&space, &rel), want = xmul(&ri, &tmp);
    // the game's value moved by what this blend changes from the plain one
    float gi[4] = {game.q[0], -game.q[1], -game.q[2], -game.q[3]}, d[4], o[4], nt[3];
    qmul(want.q, gi, d);
    qnorm(VR);
    qmul(d, VR, o);
    qnorm(o);
    float moved = 0;
    for (int k = 0; k < 3; k++) {
        float dt = want.t[k] - game.t[k];
        moved += dt * dt;
        nt[k] = VT[k] + dt;
    }
    int finite = isfinite(moved) && moved < 200 * 200;
    for (int k = 0; k < 4; k++)
        finite &= isfinite(o[k]);
    if (!finite || fabsf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3] - 1) > 1e-3f) {
        static int bad;
        if (bad++ < 5) fix_trace("WeaponHandBlend", "weapon %08X: no usable result (moved %f), left as it was", target, sqrtf(moved));
        return -1;
    }
    for (int k = 0; k < 3; k++)
        wrsf(value + 4 * k, nt[k]);
    for (int k = 0; k < 4; k++)
        wrsf(value + 0xc + 4 * k, o[k]);
    static int tr;
    if (tr++ < 10)
        fix_trace("WeaponHandBlend", "weapon %08X: %d animations blended relative to the %s (moved %.2f, turned %.3f rad)", target, n,
                  left ? "left hand" : "body", sqrtf(moved), rot_angle(want.q, game.q));
    return 1;
}
// after the update (value: the NiQuatTransform result, translate +0, rotate w x y z +0xc): -1, or the result's validity
int fme_knvse_wps_post(uint32_t b, uint32_t target, uint32_t value, float time) {
    if (wps_out.b == b && wps_out.n) {
        for (int i = 0; i < wps_out.n; i++)
            wrsf(BL_ITEM(b, wps_out.idx[i]) + 0x10, wps_out.spin[i]);
        wrs8(b + 0xc, rds8(b + 0xc) | 0x10);
    }
    wps_out.b = 0;
    if (!value || !is_weapon_node(target)) return -1;
    int hb = whb_post(b, target, value, time);
    if (!wps_on() || !FIX_ON("bEaseWeaponHolster")) return hb;
    pthread_mutex_lock(&hol_lock);
    Holster *h = NULL;
    for (int i = 0; i < 32 && !h; i++)
        if (holsters[i].node == target) h = &holsters[i];
    for (int i = 0; i < 32 && !h; i++)
        if (!holsters[i].node) h = &holsters[i], *h = (Holster){.node = target};
    if (!h) h = &holsters[target % 32], *h = (Holster){.node = target};
    uint32_t parent = rds32(target + 0x18);
    int was = h->on_hand, moved = parent != h->parent, ret = -1;
    // the time this update is given doesn't move for a blend its manager times (its items carry the times): a clock
    // of our own, which runs on while the game is paused (the ease is then over when it goes on)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    (void)time;
    float now = (float)fmod((double)ts.tv_sec, 100000.0) + (float)(ts.tv_nsec * 1e-9), dt = h->last_time ? now - h->last_time : 1;
    h->last_time = now, h->parent = parent, h->on_hand = on_right_hand(target);
    float T[3], R[4];
    for (int i = 0; i < 3; i++)
        T[i] = rdsf(value + 4 * i);
    for (int i = 0; i < 4; i++)
        R[i] = rdsf(value + 0xc + 4 * i);
    int tv = T[0] != -INFINITY, rv = R[1] != -INFINITY;
    int from_last = h->easing && !moved && !tv && !rv;   // nothing left in the blend in the middle of the ease
    if (!(tv && rv) && !from_last) {
        h->easing = 0;
        goto out;
    }
    if (from_last) memcpy(T, h->last_t, sizeof T), memcpy(R, h->last_r, sizeof R);
    if (moved) {
        h->easing = 0;
        if (!was || !parent || h->on_hand || dt < 0 || dt >= HOLSTER_EASE || !has_detach_item(b)) goto out;
        float pm[3][3], pt[3], ps, wm[3][3], wt[3], ws;
        world_of(parent, pm, pt, &ps);
        world_of(target, wm, wt, &ws);   // still where the hand had it: the last update's
        if (!(ps > 0)) goto out;
        float lm[3][3], lt[3], off[3] = {wt[0] - pt[0], wt[1] - pt[1], wt[2] - pt[2]};
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                lm[r][c] = pm[0][r] * wm[0][c] + pm[1][r] * wm[1][c] + pm[2][r] * wm[2][c];   // parent^T * world
        for (int a = 0; a < 3; a++)
            lt[a] = (pm[0][a] * off[0] + pm[1][a] * off[1] + pm[2][a] * off[2]) / ps;
        float lq[4], bq[4] = {R[0], R[1], R[2], R[3]}, inv[4];
        m2q(lm, lq);
        qnorm(lq), qnorm(bq);
        inv[0] = bq[0], inv[1] = -bq[1], inv[2] = -bq[2], inv[3] = -bq[3];
        qmul(lq, inv, h->roff);
        if (h->roff[0] < 0)
            for (int i = 0; i < 4; i++)
                h->roff[i] = -h->roff[i];
        for (int i = 0; i < 3; i++)
            h->toff[i] = lt[i] - T[i];
        h->elapsed = 0, h->easing = 1;
        static int n;
        if (n++ < 10) fix_trace("EaseWeaponHolster", "weapon %08X eases into its holster from %.1f units away", target, sqrtf(h->toff[0] * h->toff[0] + h->toff[1] * h->toff[1] + h->toff[2] * h->toff[2]));
    } else if (h->easing && dt > 0)
        h->elapsed += dt;
    if (!h->easing) goto out;
    memcpy(h->last_t, T, sizeof T), memcpy(h->last_r, R, sizeof R);
    float p = h->elapsed / HOLSTER_EASE;
    if (p >= 1) {
        h->easing = 0;
        if (from_last) {
            for (int i = 0; i < 3; i++)
                wrsf(value + 4 * i, T[i]);
            for (int i = 0; i < 4; i++)
                wrsf(value + 0xc + 4 * i, R[i]);
            ret = 1;
        }
        goto out;
    }
    float rem = (1 - p) * (1 - p) * (1 - p), th = acosf(h->roff[0] > 1 ? 1 : h->roff[0]), sv = sinf(th), part[4], out_r[4];
    part[0] = cosf(rem * th);
    for (int i = 1; i < 4; i++)
        part[i] = sv > 1e-6f ? h->roff[i] / sv * sinf(rem * th) : 0;
    qmul(part, R, out_r);
    qnorm(out_r);
    for (int i = 0; i < 3; i++)
        wrsf(value + 4 * i, T[i] + h->toff[i] * rem);
    for (int i = 0; i < 4; i++)
        wrsf(value + 0xc + 4 * i, out_r[i]);
    if (from_last) ret = 1;
out:
    pthread_mutex_unlock(&hol_lock);
    return ret >= 0 ? ret : hb;
}

// ---- respectEndKey / respectTextKeys (1st person KFs): the game times the player's actions (hits, reload rounds, the
// end of an attack or reload) by the keys of the third person sequence, also in the first person view. A first person
// KF with one of these text keys has the third person sequence of its group take its key times and blends instead:
// the sequence gets a copy of its anim group (TESAnimGroup +0x74) with the first person one's key times (+0x14) and
// blends (+0x29..+0x2b), and its a: (next attack) key comes from the first person KF (AnimData::GetNextWeaponSequenceKey,
// 0x495e6c). The copy is taken back once no first person KF claims it (a frame later), and AnimData::LoadAnimation's
// check that it has a KF already (0x490768) sees the original. With it, two fixes of the first person KFs:
// bFixWrongAKeyInRespectEndKeyAnim (an attack's a: key naming another attack, where the third person KF doesn't have
// that key too, names its own attack again) and bFixMissingPrnKey / bFixWrongPrnKey (an equip or unequip without a prn:
// node, or naming one the skeleton doesn't have, uses Bip01 R Hand for an equip and Bip01 Translate for an unequip).
typedef struct {
    uint32_t a3, a1, orig, copy;
    int claimed;
} RekSwap;
static RekSwap reks[8];
static int nreks;
static pthread_mutex_t rek_lock = PTHREAD_MUTEX_INITIALIZER;
static int key_line_is(uint32_t seq, const char *word) {   // a text key line that is the word (any case)
    uint32_t arr;
    int n = kf_keys(seq, &arr);
    size_t wl = strlen(word);
    for (int i = 0; i < n; i++) {
        const char *t = gp(rds32(arr + 8 * i + 4));
        while (t && *t) {
            while (*t == '\r' || *t == '\n' || *t == ' ')
                t++;
            size_t l = strcspn(t, "\r\n");
            while (l && t[l - 1] == ' ')
                l--;
            if (l == wl && !strncasecmp(t, word, wl)) return 1;
            t += strcspn(t, "\r\n");
        }
    }
    return 0;
}
static int respects_end_key(uint32_t seq) {
    static __thread uint32_t last_seq, last_keys;
    static __thread int last;
    uint32_t keys = rds32(seq + 0x20);
    if (seq == last_seq && keys == last_keys) return last;
    last_seq = seq, last_keys = keys;
    return last = !kf_no_fix(seq) && (key_line_is(seq, "respectEndKey") || key_line_is(seq, "respectTextKeys"));
}
// TESAnimGroup key times (a SimpleFixedArray at +0x14): its count and data, whichever order they have
static void group_times(uint32_t g, uint32_t *count_at, uint32_t *data_at) {
    if (rds32(g + 0x14) < 0x10000)
        *count_at = g + 0x14, *data_at = g + 0x18;
    else
        *data_at = g + 0x14, *count_at = g + 0x18;
}
static void copy_times(uint32_t to, uint32_t from) {
    uint32_t tc, td, fc, fd;
    group_times(to, &tc, &td);
    group_times(from, &fc, &fd);
    uint32_t n = rds32(fc), src = rds32(fd);
    if (n > 256 || (n && src < 0x10000)) n = 0;
    uint32_t data = n ? gcalloc(n, 4) : 0;
    for (uint32_t i = 0; i < n; i++)
        wrs32(data + 4 * i, rds32(src + 4 * i));
    wrs32(tc, n), wrs32(td, data);   // the old array of a copy of ours is left: a key lookup may be reading it
    for (int i = 0x29; i <= 0x2b; i++)
        wrs8(to + i, rds8(from + i));
}
static void rek_apply(uint32_t a3, uint32_t a1) {
    uint32_t times = rds32(a1 + 0x74), cur = rds32(a3 + 0x74);
    if (times < 0x10000 || cur < 0x10000) return;
    pthread_mutex_lock(&rek_lock);
    RekSwap *s = NULL;
    for (int i = 0; i < nreks && !s; i++)
        if (reks[i].a3 == a3) s = &reks[i];
    if (s && cur == s->copy) {
        if (s->a1 != a1) copy_times(s->copy, times), s->a1 = a1;
        s->claimed = 1;
        pthread_mutex_unlock(&rek_lock);
        return;
    }
    if (!s && nreks < 8) s = &reks[nreks++], s->a3 = a3;
    if (!s) {
        pthread_mutex_unlock(&rek_lock);
        return;
    }
    uint32_t copy = gcalloc(1, 0x40);   // never freed by the game: its count never comes down to 0
    for (int i = 0; i < 0x3c; i += 4)
        wrs32(copy + i, rds32(cur + i));
    wrs32(copy + 4, 0x100000);
    copy_times(copy, times);
    s->a1 = a1, s->orig = cur, s->copy = copy, s->claimed = 1;
    wrs32(a3 + 0x74, copy);
    pthread_mutex_unlock(&rek_lock);
    static int n;
    if (n++ < 20) {
        uint32_t c3, d3, c1, d1;
        group_times(cur, &c3, &d3);
        group_times(copy, &c1, &d1);
        fix_trace("RespectEndKey", "%s takes the key times of %s (%u keys, last %.3f; its own %u, last %.3f)", SEQ_NAME(a3), SEQ_NAME(a1),
                  rds32(c1), rds32(c1) ? rdsf(rds32(d1) + 4 * (rds32(c1) - 1)) : 0.0f, rds32(c3),
                  rds32(c3) ? rdsf(rds32(d3) + 4 * (rds32(c3) - 1)) : 0.0f);
    }
}
static void rek_keep(uint32_t a3) {
    pthread_mutex_lock(&rek_lock);
    for (int i = 0; i < nreks; i++)
        if (reks[i].a3 == a3 && rds32(a3 + 0x74) == reks[i].copy) reks[i].claimed = 1;
    pthread_mutex_unlock(&rek_lock);
}
static void rek_end_frame(void) {
    if (!nreks) return;
    pthread_mutex_lock(&rek_lock);
    for (int i = 0; i < nreks; i++) {
        RekSwap *s = &reks[i];
        if (s->claimed) {
            s->claimed = 0;
            continue;
        }
        if (rds32(s->a3 + 0x74) == s->copy) wrs32(s->a3 + 0x74, s->orig);
        reks[i--] = reks[--nreks];
    }
    pthread_mutex_unlock(&rek_lock);
}
static uint32_t rek_source(uint32_t a3) {   // the first person sequence whose times a3 has, or 0
    if (!nreks || !a3) return 0;
    uint32_t r = 0;
    pthread_mutex_lock(&rek_lock);
    for (int i = 0; i < nreks && !r; i++)
        if (reks[i].a3 == a3 && rds32(a3 + 0x74) == reks[i].copy) r = reks[i].a1;
    pthread_mutex_unlock(&rek_lock);
    return r;
}
// a: key lookup (after 0x495e6c, which took the weapon section's text keys)
uint32_t fme_knvse_rek_text_keys(uint32_t seq, uint32_t keys) {
    uint32_t a1 = rek_source(seq);
    return a1 ? rds32(a1 + 0x20) : keys;
}
// LoadAnimation's anim group check (0x490768 notes the sequence, 0x49076d gets its group)
static __thread uint32_t rek_noted;
void fme_knvse_rek_note(uint32_t seq) {
    rek_noted = seq;
}
uint32_t fme_knvse_rek_group(uint32_t group) {
    uint32_t seq = rek_noted, r = group;
    rek_noted = 0;
    if (!nreks || !seq) return group;
    pthread_mutex_lock(&rek_lock);
    for (int i = 0; i < nreks; i++)
        if (reks[i].a3 == seq && group == reks[i].copy) r = reks[i].orig;
    pthread_mutex_unlock(&rek_lock);
    return r;
}
// bFixWrongAKeyInRespectEndKeyAnim
static void fix_a_key(uint32_t a1, uint32_t ad3) {
    if (!FIX_ON("bFixWrongAKeyInRespectEndKeyAnim")) return;
    static const char chars[] = "345678l";
    static int ids[7] = {-2};
    if (ids[0] == -2) {
        groups_init();
        const char *nm[7] = {"Attack3", "Attack4", "Attack5", "Attack6", "Attack7", "Attack8", "AttackLeft"};
        for (int i = 0; i < 7; i++)
            ids[i] = group_named(nm[i]);
    }
    unsigned g = SEQ_GROUP(a1);
    if (g == 0xffff) return;
    int base = (int)(g & 0xff), own = -1;
    const char *gn = group_names[base];
    if (strlen(gn) > 2 && !strcasecmp(gn + strlen(gn) - 2, "IS")) base -= 3;   // an attack in the sights: its attack
    for (int i = 0; i < 7; i++)
        if (ids[i] == base) own = i;
    if (own < 0) return;
    uint32_t arr;
    int n = kf_keys(a1, &arr);
    for (int i = 0; i < n; i++) {
        uint32_t at = arr + 8 * i + 4;
        const char *t = gp(rds32(at));
        if (!t || t[0] != 'a' || t[1] != ':') continue;
        const char *p = strchr(chars, tolower((unsigned char)t[2]));
        if (!p || !t[2] || p - chars == own) return;
        uint32_t a3 = AD_SEQ(ad3, 4), arr3;   // the third person KF has the same key: meant so
        int n3 = a3 ? kf_keys(a3, &arr3) : 0;
        for (int j = 0; j < n3; j++)
            if (rds32(arr3 + 8 * j + 4) == rds32(at)) return;
        char nt[4] = {'a', ':', chars[own], 0};
        fix_trace("WrongAKeyInRespectEndKeyAnim", "%s: %s -> %s", SEQ_NAME(a1), t, nt);
        fixed_string_set(at, nt);
        return;
    }
}
// bFixMissingPrnKey / bFixWrongPrnKey: the anim group's parent node (+0x30)
static void fix_prn(uint32_t a1, uint32_t ad1) {
    int eq, uneq, hol;
    unsigned g = SEQ_GROUP(a1);
    uint32_t grp = rds32(a1 + 0x74);
    if (g == 0xffff || grp < 0x10000 || !wps_groups(&eq, &uneq, &hol)) return;
    int base = (int)(g & 0xff);
    if (base != eq && base != uneq) return;
    const char *want = base == eq ? "Bip01 R Hand" : "Bip01 Translate";
    uint32_t prn = rds32(grp + 0x30);
    if (!prn) {
        if (!FIX_ON("bFixMissingPrnKey")) return;
        fix_trace("MissingPrnKey", "%s: no prn: key, %s", SEQ_NAME(a1), want);
        fixed_string_set(grp + 0x30, want);
        return;
    }
    if (!FIX_ON("bFixWrongPrnKey")) return;
    const char *pn = gp(prn);
    if (pn && (!strcmp(pn, "Bip01 R Hand") || !strcmp(pn, "Bip01 Translate"))) return;
    uint32_t root = rds32(ad1 + 8);   // the skeleton's root: does it have the node?
    if (root < 0x10000) return;
    uint32_t h = gcalloc(1, 4);
    wrs32(h, prn);
    uint32_t found = fx->call_this(rds32(rds32(root) + 0x9c), root, 1, &h);
    gfree(h);
    if (found) return;
    fix_trace("WrongPrnKey", "%s: no node %s, %s", SEQ_NAME(a1), pn ? pn : "?", want);
    fixed_string_set(grp + 0x30, want);
}
// every frame, first person: the third person sequences of the first person KFs that respect their keys
static void respect_end_key_frame(uint32_t pl) {
    rek_end_frame();
    if (!player_in_1st()) return;
    uint32_t ad1 = anim_data_1st(), ad3 = anim_data_3rd(pl);
    if (!ad1 || !ad3) return;
    for (int s = 0; s < 8; s++) {
        uint32_t a1 = AD_SEQ(ad1, s);
        if (!a1 || SEQ_GROUP(a1) == 0xffff || !respects_end_key(a1)) continue;
        uint32_t a3 = AD_SEQ(ad3, s);
        if (!a3 || SEQ_GROUP(a3) == 0xffff || (SEQ_GROUP(a3) & 0xff) != (SEQ_GROUP(a1) & 0xff)) continue;
        if (SEQ_STATE(a1) != 0) {
            fix_a_key(a1, ad3);
            fix_prn(a1, ad1);
            rek_apply(a3, a1);
        } else
            rek_keep(a3);
    }
}
// TransitionToSequence of the player's third person skeleton in the first person view: the first person KF of the
// group, if it respects its keys, gives its times (and blends) before the start; with a noBlend key, no blend
void fme_knvse_rek_start(uint32_t ad, uint32_t dest, unsigned group) {
    uint32_t pl = player();
    if (!dest || !pl || ad != anim_data_3rd(pl) || !player_in_1st() || group == 0xffff) return;
    uint32_t ad1 = anim_data_1st(), a1 = ad1 ? group_sequence(ad1, group) : 0;
    if (!a1 || !respects_end_key(a1)) return;
    if (key_line_is(a1, "noBlend"))
        wrs8(ad + 0x120, 1);
    else
        rek_apply(dest, a1);
}

// ---- bJamAfterShot (off by default): a weapon whose condition rolls a jam fires that shot, its attack plays to the
// end (an attack loop to the end of its cycle) and then the jam plays, in place of the game jamming before the shot.
// The roll (RandomBool in Actor::StartAttack 0x89388c and Actor::FiresWeapon 0x893fee) is noted and reported as no
// jam; the next shot of that weapon (TESObjectWEAP::Fire from 0x8bade9) within JAM_LIFE turns it into a jam waiting
// for the weapon sequence that shot to end. Attacking again meanwhile (the player's press, an NPC's next roll) jams at
// once. No jam when the shot empties the magazine: the reload follows instead.
#define JAM_LIFE 3.0f
#define NJAM 16
typedef struct {
    uint32_t id;        // the actor's form ID
    uint32_t weapon;    // the weapon that rolled the jam
    float roll;         // when it rolled (the actor's Animation time)
    uint32_t attack;    // waiting: the weapon sequence that shot
    float last, shot;   // waiting: its last time, when the shot was fired
} Jam;
static Jam jams[NJAM];

static int jam_on(void) { return FIX_ON("bJamAfterShot"); }
static float jam_clock(uint32_t actor) {
    uint32_t ad = anim_data_3rd(actor);
    return ad ? rdsf(ad + 0xd0) : 0.0f;
}
static Jam *jam_find(uint32_t actor, int make) {
    uint32_t id = FORM_ID(actor);
    Jam *free_ = NULL;
    for (int i = 0; i < NJAM; i++) {
        if (jams[i].id == id) return &jams[i];
        if (!jams[i].id && !free_) free_ = &jams[i];
    }
    if (!make) return NULL;
    if (!free_) free_ = &jams[0];   // full: the oldest slot goes
    memset(free_, 0, sizeof *free_);
    free_->id = id;
    return free_;
}
// the weapon section's sequence where the actor's keys act: the player's view, an NPC's own
static uint32_t jam_key_seq(uint32_t actor) {
    uint32_t ad = anim_data(actor, -1);
    return ad ? rds32(ad + 0xe0 + 4 * 4) : 0;
}
static int jam_playing(uint32_t seq) {
    uint32_t st = seq ? rds32(seq + 0x44) : 0;
    return st == 1 || st == 2 || st == 5;
}
static int jam_is_attack(uint32_t seq) {
    uint32_t g = seq_anim_group(seq);
    return g && (fx->call_this(0x004937e0u, g, 0, NULL) & 0xff);   // TESAnimGroup::IsAttack
}
static int jam_is_loop(uint32_t seq) {
    uint32_t g = seq_anim_group(seq);
    unsigned id = g ? rds16(g + 0x10) & 0xff : 0;
    return id >= 0x4a && id <= 0x4f;   // AttackLoop .. AttackLoopISDown
}
// the attack loop timer of a middle-high or high process (game time to the burst's next shot; 0 ends the loop)
static uint32_t jam_timer(uint32_t actor) {
    uint32_t proc = rds32(actor + 0x68);
    return proc && rds32(proc + 0x28) <= 1 ? proc + 0x1d4 : 0;
}
static int jam_clip_empty(uint32_t actor) {
    uint32_t proc = rds32(actor + 0x68);
    if (!proc || rds32(proc + 0x28) > 1) return 0;
    uint32_t ammo = rds32(proc + 0x118);   // the clip's inventory entry, count at +4
    return ammo && rds32(ammo + 4) == 0;
}
// as Actor::FiresWeapon plays a jam in place of an attack: the weapon's Jam group, the reload action, the view
static void jam_start(uint32_t actor, uint32_t weapon) {
    uint32_t ad = anim_data_3rd(actor);
    if (!ad || jam_clip_empty(actor) || weapon_of(actor) != weapon) return;
    uint32_t z = 0;
    uint32_t group = (fx->call_this(0x0051e2a0u, weapon, 1, &z) & 0xff) + 0x17;   // TESObjectWEAP::GetReloadAnimGroup
    uint32_t q[4] = {group, 0, 0, 0};
    uint32_t full = fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xffff;
    if (fx->call(0x005f2440u, 1, &full) != group) return;   // no Jam animation for this weapon
    uint32_t a[2] = {group, ad};
    fx->call_this(0x008b28c0u, actor, 2, a);   // Actor::StartWeaponGroup
    uint32_t act[2] = {9, rds32(ad + 0xe0 + 4 * 4)};
    fx->call_this(0x008a73e0u, actor, 2, act);   // the reload action, for the weapon sequence
    uint32_t v[2] = {full, 1};
    fx->call_this(rds32(rds32(actor) + 0x4b0), actor, 2, v);   // the first person view's animation
    // the burst ends: no more shots, and the next attack starts a new one
    uint32_t t = jam_timer(actor), proc = rds32(actor + 0x68);
    if (t) wrsf(t, 0.0f);
    uint32_t no = 0;
    fx->call_this(rds32(rds32(proc) + 0x6e0), proc, 1, &no);   // sustained fire off
    if (rds32(proc + 0x28) == 0) wrs8(proc + 0x2f4, 0);         // no forced shot
    wrs32(actor + 0x110, 0xff);                                 // no queued attack
    fix_trace("JamAfterShot", "%08X jams after its shot (group %04X)", FORM_ID(actor), full);
}
static void jam_play(uint32_t actor, Jam *j) {
    uint32_t w = j->weapon;
    memset(j, 0, sizeof *j);
    jam_start(actor, w);
}
static void jam_release_timer(uint32_t actor) {
    uint32_t t = jam_timer(actor);
    if (t && rdsf(t) >= 500.0f) wrsf(t, 0.0f);
}

// RandomBool's answer to whether the attack jams
int fme_knvse_jam_roll(uint32_t actor, int jams) {
    jams &= 0xff;
    if (!jam_on() || !is_actor(actor) || !weapon_of(actor)) return jams;
    Jam *j = jam_find(actor, 0);
    if (j && j->attack) {   // a jam waits for its attack and another starts (an NPC's): it jams now, as the game would
        memset(j, 0, sizeof *j);
        jam_release_timer(actor);
        return 1;
    }
    if (!jams) return 0;
    j = jam_find(actor, 1);
    j->weapon = weapon_of(actor);
    j->roll = jam_clock(actor);
    return 0;
}
// a shot of the weapon was fired
void fme_knvse_jam_fired(uint32_t weapon, uint32_t actor) {
    if (!is_actor(actor)) return;
    Jam *j = jam_find(actor, 0);
    if (!j || j->attack) return;
    int due = j->weapon == weapon && jam_clock(actor) - j->roll < JAM_LIFE;
    memset(j, 0, sizeof *j);
    if (!due || !jam_on() || jam_clip_empty(actor)) return;
    uint32_t seq = jam_key_seq(actor);
    if (!jam_is_attack(seq) || !jam_playing(seq)) {
        jam_start(actor, weapon);
        return;
    }
    j->id = FORM_ID(actor);
    j->weapon = weapon;
    j->attack = seq;
    j->last = rdsf(seq + 0x3c);
    j->shot = jam_clock(actor);
    uint32_t t = jam_timer(actor);
    if (t && jam_is_loop(seq)) wrsf(t, 1000.0f);   // no more shots, and the loop is not ended (it ends at 0)
}
// the player presses attack (PlayerCharacter::CheckUserInputAttacks): nonzero when the waiting jam plays instead
int fme_knvse_jam_press(uint32_t pl) {
    Jam *j = jam_find(pl, 0);
    if (!j || !j->attack) return 0;
    uint32_t proc = rds32(pl + 0x68);
    if (proc && (fx->call_this(rds32(rds32(proc) + 0x6dc), proc, 0, NULL) & 0xff)) return 0;   // sustained fire
    jam_play(pl, j);
    return 1;
}
static void jam_frame(void) {
    for (int i = 0; i < NJAM; i++) {
        Jam *j = &jams[i];
        if (!j->id) continue;
        uint32_t actor = fx->lookup_form(j->id);
        if (!actor || !is_actor(actor) || !rds32(actor + 0x68)) {
            memset(j, 0, sizeof *j);
            continue;
        }
        float now = jam_clock(actor);
        if (!j->attack) {   // a roll no shot followed
            if (now - j->roll > JAM_LIFE || now < j->roll) memset(j, 0, sizeof *j);
            continue;
        }
        uint32_t seq = jam_key_seq(actor);
        float t = seq ? rdsf(seq + 0x3c) : 0.0f;
        int ended = seq != j->attack || !jam_playing(seq) || t >= rdsf(seq + 0x30)
            || (rds32(seq + 0x24) == 0 && t < j->last - 0.01f)   // a loop went around
            || now - j->shot > JAM_LIFE || now < j->shot;
        if (!ended) {
            j->last = t;
            continue;
        }
        if (weapon_of(actor) == j->weapon) jam_play(actor, j);
        else {
            memset(j, 0, sizeof *j);
            jam_release_timer(actor);
        }
    }
}

// ---- additive animations (SetAnimAdditive): a sequence made additive no longer takes its share of each bone's blend;
// what it adds is its own pose's difference from a reference pose (a time of another animation, by default the
// actor's idle), put on top of the blended pose, by the sequence's weight and ease, and by a weight per bone
// (SetAnimAdditiveInterpsWeightMult). Unless it ignores priorities, a bone takes it only where nothing of a higher
// priority plays.
#define NADD 16
#define NADDB 160
typedef struct {
    uint32_t interp;
    float t[3], r[4], s;   // the reference pose (an invalid component: -INFINITY)
    float mult;
} AddBone;
typedef struct {
    uint32_t seq;
    int ignore_prio, n;
    AddBone b[NADDB];
} Additive;
static Additive adds[NADD];
static int nadd;
static pthread_mutex_t add_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct {
    uint32_t b;
    int n;
    uint8_t idx[8];
    float spin[8];
    AddBone bone[8];
} add_out;
static __thread uint32_t add_scratch;   // a NiQuatTransform in guest memory, per thread

static Additive *add_of_seq(uint32_t seq) {
    for (int i = 0; i < nadd; i++)
        if (adds[i].seq == seq) return &adds[i];
    return NULL;
}
static AddBone *add_bone(uint32_t interp, int *ignore) {   // with add_lock held
    for (int i = 0; i < nadd; i++)
        for (int k = 0; k < adds[i].n; k++)
            if (adds[i].b[k].interp == interp) {
                *ignore = adds[i].ignore_prio;
                return &adds[i].b[k];
            }
    return NULL;
}
// an interpolator's value at a time (NiInterpolator::Update, vtable +0x8c), into add_scratch: 0 when it has none
static int interp_value(uint32_t interp, float t, uint32_t target, float *T, float *R, float *S) {
    if (!add_scratch) add_scratch = fx->alloc(0x20);
    if (!add_scratch || !interp) return 0;
    for (int i = 0; i < 8; i++)
        wrsf(add_scratch + 4 * i, -INFINITY);
    uint32_t a[3];
    memcpy(&a[0], &t, 4);
    a[1] = target, a[2] = add_scratch;
    if (!(fx->call_this(rds32(rds32(interp) + 0x8c), interp, 3, a) & 0xff)) return 0;
    for (int i = 0; i < 3; i++)
        T[i] = rdsf(add_scratch + 4 * i);
    for (int i = 0; i < 4; i++)
        R[i] = rdsf(add_scratch + 0xc + 4 * i);
    *S = rdsf(add_scratch + 0x1c);
    return 1;
}
// before a blend's update: its additive items are taken out of the blend (their ease, as bFixWeaponParentSwitch does)
void fme_knvse_add_pre(uint32_t b) {
    add_out.b = 0, add_out.n = 0;
    if (!nadd) return;
    unsigned size = BL_SIZE(b);
    if (size > 64 || BL_COUNT(b) < 2) return;
    pthread_mutex_lock(&add_lock);
    int top = -128;   // the highest priority among the others that play
    for (unsigned i = 0; i < size; i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        int ig;
        if (!interp || rdsf(it + 4) <= 0 || rdsf(it + 0x10) <= 0 || add_bone(interp, &ig)) continue;
        int p = (int8_t)rds8(it + 0xc);
        if (p > top) top = p;
    }
    for (unsigned i = 0; i < size && add_out.n < 8; i++) {
        uint32_t it = BL_ITEM(b, i), interp = rds32(it);
        int ig = 0;
        AddBone *ab = interp ? add_bone(interp, &ig) : NULL;
        if (!ab) continue;
        float spin = rdsf(it + 0x10);
        int applies = ig || (int8_t)rds8(it + 0xc) >= top;
        add_out.idx[add_out.n] = (uint8_t)i;
        add_out.spin[add_out.n] = spin;
        add_out.bone[add_out.n] = *ab;
        if (!applies) add_out.bone[add_out.n].mult = 0;
        add_out.n++;
        wrsf(it + 0x10, 0);
    }
    pthread_mutex_unlock(&add_lock);
    if (add_out.n) {
        add_out.b = b;
        wrs8(b + 0xc, rds8(b + 0xc) | 0x10);   // normalized weights to be worked out again
    }
}
// after it: their ease back, and what they add put on the blended value; 1 when the value was written
int fme_knvse_add_post(uint32_t b, uint32_t target, uint32_t value, float time, int ok) {
    if (add_out.b != b || !add_out.n) return -1;
    int n = add_out.n, wrote = -1;
    float dmax = 0;
    add_out.b = 0, add_out.n = 0;
    for (int i = 0; i < n; i++)
        wrsf(BL_ITEM(b, add_out.idx[i]) + 0x10, add_out.spin[i]);
    wrs8(b + 0xc, rds8(b + 0xc) | 0x10);
    if (!value || !ok) return -1;
    int mc = rds8(b + 0xc) & 1;
    float T[3], R[4], S = rdsf(value + 0x1c);
    for (int k = 0; k < 3; k++)
        T[k] = rdsf(value + 4 * k);
    for (int k = 0; k < 4; k++)
        R[k] = rdsf(value + 0xc + 4 * k);
    for (int i = 0; i < n; i++) {
        AddBone *ab = &add_out.bone[i];
        uint32_t it = BL_ITEM(b, add_out.idx[i]);
        float w = rdsf(it + 4) * add_out.spin[i] * ab->mult;
        if (!(w > 0)) continue;
        if (w > 1) w = 1;
        float at[3], ar[4], as;
        if (!interp_value(ab->interp, mc ? rdsf(it + 0x14) : time, target, at, ar, &as)) continue;
        if (T[0] != -INFINITY && at[0] != -INFINITY && ab->t[0] != -INFINITY)
            for (int k = 0; k < 3; k++)
                T[k] += (at[k] - ab->t[k]) * w;
        if (R[1] != -INFINITY && ar[1] != -INFINITY && ab->r[1] != -INFINITY) {
            float inv[4] = {ab->r[0], -ab->r[1], -ab->r[2], -ab->r[3]}, d[4], part[4], o[4];
            qnorm(inv);
            qnorm(ar);
            qmul(inv, ar, d);   // the reference to the additive pose
            if (d[0] < 0)
                for (int k = 0; k < 4; k++)
                    d[k] = -d[k];
            float th = acosf(d[0] > 1 ? 1 : d[0]), sv = sinf(th);
            part[0] = cosf(w * th);
            for (int k = 1; k < 4; k++)
                part[k] = sv > 1e-6f ? d[k] / sv * sinf(w * th) : 0;
            qmul(R, part, o);
            qnorm(o);
            memcpy(R, o, sizeof R);
        }
        if (S != -INFINITY && as != -INFINITY && ab->s != -INFINITY && ab->s > 0) S *= 1 + (as / ab->s - 1) * w;
        wrote = 1;
        if (at[0] != -INFINITY && ab->t[0] != -INFINITY)
            dmax = fmaxf(dmax, w * sqrtf((at[0] - ab->t[0]) * (at[0] - ab->t[0]) + (at[1] - ab->t[1]) * (at[1] - ab->t[1]) + (at[2] - ab->t[2]) * (at[2] - ab->t[2])));
    }
    if (wrote > 0) {
        for (int k = 0; k < 3; k++)
            wrsf(value + 4 * k, T[k]);
        for (int k = 0; k < 4; k++)
            wrsf(value + 0xc + 4 * k, R[k]);
        wrsf(value + 0x1c, S);
        static int tr;
        if (tr++ < 5) fix_trace("Additive", "bone %08X: %d additive item(s) put on its blend (moves it %.2f; rotation %.3f %.3f %.3f %.3f)", target, n, dmax, R[0], R[1], R[2], R[3]);
    }
    return wrote;
}

// SetAnimAdditive path [first person] [reference path] [reference time] [ignore priorities]
static int c_setanimadditive(const FMECall *c, double *r) {
    ARGS(5);
    char p[600], rp[600];
    arg_path(&a[0], p, sizeof p);
    rp[0] = 0;
    if (HAS(2)) arg_path(&a[2], rp, sizeof rp);
    uint32_t actor = c->this_obj;
    if (!p[0] || !is_actor(actor)) return 1;
    int fp = opt_int(&a[1], -1);
    if (fp < 0) fp = actor == player() && player_in_1st();
    uint32_t ad = anim_data(actor, fp);
    if (!ad) return 1;
    uint32_t seq = actor_sequence(ad, p), ref = rp[0] ? actor_sequence(ad, rp) : 0;
    if (!rp[0]) {
        groups_init();
        uint32_t q[4] = {0, weapon_info(actor), 0, ad};   // the idle of the weapon in hand
        ref = group_sequence(ad, fx->call_this(FNV_ANIM_ACTOR_GROUP, actor, 4, q) & 0xffff);
        if (!ref) ref = group_sequence(ad, 0);
    }
    if (!seq || !ref) return 1;
    float rt = HAS(3) ? a[3].f : 0.0f;
    uint32_t n = SEQ_NBLOCKS(seq);
    if (n > 1024 || rds32(seq + 0x14) < 0x10000 || rds32(seq + 0x18) < 0x10000) return 1;
    pthread_mutex_lock(&add_lock);
    Additive *ad_ = add_of_seq(seq);
    if (!ad_ && nadd < NADD) ad_ = &adds[nadd], memset(ad_, 0, sizeof *ad_), ad_->seq = seq;
    pthread_mutex_unlock(&add_lock);
    if (!ad_) return 1;
    Additive tmp = {.seq = seq, .ignore_prio = HAS(4) && a[4].u != 0};
    for (uint32_t i = 0; i < n && tmp.n < NADDB; i++) {
        uint32_t blk = SEQ_BLOCK(seq, i), interp = rds32(blk), tag = SEQ_TAG_NAME(seq, i);
        if (!interp || tag < 0x10000) continue;
        uint32_t rb = block_by_text(ref, (const char *)gp(tag));
        AddBone ab = {.interp = interp, .mult = 1};
        if (!rb || !interp_value(rds32(rb), rt, 0, ab.t, ab.r, &ab.s)) continue;   // a bone the reference doesn't move
        for (int k = 0; k < ad_->n; k++)
            if (ad_->b[k].interp == interp) ab.mult = ad_->b[k].mult;   // made additive again: its weights stay
        tmp.b[tmp.n++] = ab;
    }
    pthread_mutex_lock(&add_lock);
    *ad_ = tmp;
    if (ad_ == &adds[nadd]) nadd++;
    pthread_mutex_unlock(&add_lock);
    fix_trace("Additive", "%s is additive over %s at %.2f: %d bones", p, SEQ_NAME(ref), rt, tmp.n);
    *r = 1;
    return 1;
}
// IsAnimAdditive path
static int c_isanimadditive(const FMECall *c, double *r) {
    ARGS(1);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t s = is_actor(c->this_obj) ? find_seq(c->this_obj, p, -1, NULL) : 0;
    pthread_mutex_lock(&add_lock);
    *r = s && add_of_seq(s);
    pthread_mutex_unlock(&add_lock);
    return 1;
}
// SetAnimAdditiveInterpsWeightMult path bone weight recursive [first person]: the bone (and with recursive, the bones
// under it) take that share of what the additive animation adds
static void add_mult_node(Additive *ad_, uint32_t seq, uint32_t node, float w, int rec, int depth) {
    uint32_t nm = rds32(node + 8);
    if (nm >= 0x10000) {
        uint32_t blk = block_by_text(seq, (const char *)gp(nm)), interp = blk ? rds32(blk) : 0;
        for (int k = 0; interp && k < ad_->n; k++)
            if (ad_->b[k].interp == interp) ad_->b[k].mult = w;
    }
    if (!rec || depth > 64 || !fx->call_this(rds32(rds32(node) + 0xc), node, 0, NULL)) return;   // GetAsNiNode
    // NiNode children: NiTArray at +0x9c {vtable, data +4, capacity +8, size +0xa}
    uint32_t data = rds32(node + 0xa0);
    unsigned cap = rds16(node + 0xa4);
    if (data < 0x10000 || cap > 512) return;
    for (unsigned i = 0; i < cap; i++) {
        uint32_t ch = rds32(data + 4 * i);
        if (ch >= 0x10000) add_mult_node(ad_, seq, ch, w, rec, depth + 1);
    }
}
static int c_setanimadditiveinterpsweightmult(const FMECall *c, double *r) {
    ARGS(5);
    char p[600];
    arg_path(&a[0], p, sizeof p);
    uint32_t actor = c->this_obj;
    if (!is_actor(actor)) return 1;
    int fp = opt_int(&a[4], -1);
    if (fp < 0) fp = actor == player() && player_in_1st();
    uint32_t ad = anim_data(actor, fp), seq = ad ? actor_sequence(ad, p) : 0, root = ad ? rds32(ad + 0xc) : 0;   // Bip01
    if (!seq || root < 0x10000) return 1;
    uint32_t slot = gcalloc(1, 4);   // GetObjectByName takes a NiFixedString&
    fixed_string_set(slot, a[1].s);
    uint32_t bone = rds32(slot) ? fx->call_this(rds32(rds32(root) + 0x9c), root, 1, &slot) : 0, h = rds32(slot);
    if (h >= 0x10000) __atomic_fetch_sub((uint32_t *)gp(h - 8), 1, __ATOMIC_SEQ_CST);
    gfree(slot);
    if (!bone) return 1;
    pthread_mutex_lock(&add_lock);
    Additive *ad_ = add_of_seq(seq);
    if (ad_) add_mult_node(ad_, seq, bone, a[2].f, a[3].u != 0, 0);
    pthread_mutex_unlock(&add_lock);
    *r = ad_ != NULL;
    return 1;
}

// Reuse the animation override parser for ShowOff's JSON Pointer lookups.
static Val json_value(J *j, uint8_t mod) {
    if (j->t == 3) return (Val){.type = V_STR, .s = j->s};
    if (j->t < 4) return (Val){.type = V_NUM, .n = j->n};
    uint32_t id = fme_arr_new(j->t == 4 ? ARR_ARRAY : ARR_STRINGMAP, mod);
    for (int i = 0; i < j->nkid; i++) {
        Val v = json_value(&j->kid[i], mod);
        if (j->t == 4) fme_arr_push(id, &v);
        else fme_arr_set(id, &(Val){.type = V_STR, .s = j->keys[i]}, &v);
    }
    return (Val){.type = V_ARR, .arr = id};
}
Val fme_json_pointer(const char *path, const char *pointer, uint8_t mod) {
    Val result = {.type = V_NUM};
    char rel[1024], full[2200];
    if (strlen(path) >= sizeof rel || strstr(path, "..") || (*pointer && *pointer != '/')) return result;
    strcpy(rel, path);
    for (char *p = rel; *p; p++) if (*p == '\\') *p = '/';
    if (strncasecmp(rel, "Data/", 5) || !find_ci(rel, full, sizeof full)) return result;
    struct stat st;
    if (stat(full, &st) || !S_ISREG(st.st_mode) || st.st_size > 4 * 1024 * 1024) return result;
    char *text = read_file(full);
    if (!text) return result;
    const char *p = text;
    J root;
    if (jparse(&p, &root, 0)) {
        J *node = &root;
        while (node && *pointer) {
            char key[512];
            size_t n = 0;
            pointer++;
            while (*pointer && *pointer != '/' && n + 1 < sizeof key) {
                if (*pointer == '~' && (pointer[1] == '0' || pointer[1] == '1')) {
                    key[n++] = pointer[1] == '1' ? '/' : '~';
                    pointer += 2;
                } else key[n++] = *pointer++;
            }
            if (*pointer && *pointer != '/') { node = NULL; break; }
            key[n] = 0;
            if (node->t == 4) {
                char *end;
                long idx = strtol(key, &end, 10);
                node = n && !*end && idx >= 0 && idx < node->nkid ? &node->kid[idx] : NULL;
            } else node = jget(node, key);
        }
        if (node) {
            result = json_value(node, mod);
            if (result.type == V_STR) result.s = strdup(result.s);
        }
    }
    jfree(&root);
    free(text);
    return result;
}
