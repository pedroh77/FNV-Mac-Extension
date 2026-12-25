// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// Extender sources (xNVSE, JIP LN NVSE, JohnnyGuitar NVSE) are read to learn what commands do; none of their code is
// copied or translated into this file. See CREDITS.md.
// FME: the Mac port's extension API (a native replacement for NVSE; see fme.h for the plugin side).
//
// The game's script functions live in one table of 40-byte ScriptFunctionInfo entries at 0x01190910, opcodes
// 0x1000-0x127f. cmdtable_patch.txt (applied when the exe is translated) points every instruction that indexes it at
// FME_TABLE instead and raises the opcode limit and the entry count to FME_COUNT; fme_reserve keeps that memory
// for it and fme_init copies the game's entries there and fills the rest with an inert placeholder before the game
// runs, so the game's compiler, script runner, console and conditions see every registered command as one of its own.
// Registered commands run on the host: their execute entry is a host-function address that calls the plugin.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <dirent.h>
#include <dlfcn.h>
#include <strings.h>
#include <time.h>
#include <sys/stat.h>
#include "rt32.h"
#include "cpu32.h"
#include "fme.h"

#define FME_OLD_TABLE 0x01190910u
#define FME_OLD_COUNT 0x280u
#define FME_TABLE 0x21000000u   // must match cmdtable_patch.txt
#define FME_COUNT 0x7000u       // opcodes 0x1000-0x7fff (the game keeps opcodes in signed 16 bits)
#define FME_ENTRY 40u
#define FME_RESERVE 0x00120000u         // the table (0x118000) and the placeholder's empty string
#define FME_OWN_BASE 0x7f00u            // FME's own commands
#define FME_DEV_BASE 0x7800u            // plugins that don't reserve a range
#define FNV_PARSE_PARAMS 0x005accb0u    // Script::ParseParameters (cdecl, varargs)
#define FNV_LOOKUP_FORM 0x004839c0u     // TESForm::GetFormByNumericID (cdecl)
#define FNV_CONSOLE 0x0071b160u         // ConsoleManager::Instance(bool) (cdecl)
#define FNV_CONSOLE_PRINT 0x0071d0a0u   // MenuConsole::PrintLine(fmt, va_list) (thiscall)
#define FNV_TLS_INDEX 0x0126fd98u       // the exe's TLS slot (its TLS directory's AddressOfIndex)
#define FNV_TLS_ECHO 0x268u             // in its TLS block: bConsoleEcho, set while a console command runs

enum {
    E_NAME = 0,
    E_SHORT = 4,
    E_OPCODE = 8,
    E_DESC = 0xc,
    E_NEEDSREF = 0x10,
    E_NPARAMS = 0x12,
    E_PARAMS = 0x14,
    E_EXEC = 0x18,
    E_PARSE = 0x1c,
    E_COND = 0x20,
    E_FLAGS = 0x24
};

typedef struct {
    FMEExecute fn;
    char owner[64];
    uint16_t op;
} Cmd;
static int ready;
static uint32_t default_parse, placeholder_exec;
uint32_t fme_default_parse(void) {
    return default_parse;
}
static uint16_t next_opcode = FME_DEV_BASE;
static char cur_plugin[64] = "fme";
static int ncmds;

static uint32_t entry(uint16_t op) {
    return FME_TABLE + (uint32_t)(op - 0x1000) * FME_ENTRY;
}

static void flog(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    rt_log("[fme] %s", b);
}

// the table's address range, taken while the guest window is still empty (rt_guest_window_hook: before the image,
// the modules and the heap); fme_init commits it
static void (*prev_window_hook)(void *, uint64_t);
static void fme_window_hook(void *base, uint64_t size) {
    if (prev_window_hook) prev_window_hook(base, size);
    if (getenv("FME") && !strcmp(getenv("FME"), "0")) return;
    if (gvm_alloc(FME_TABLE, FME_RESERVE, 1, 0x04) != FME_TABLE)
        rt_log("[fme] can't reserve the command table at 0x%08x: extensions off", FME_TABLE);
    else
        ready = 1;
}
void fme_reserve(void) {
    prev_window_hook = rt_guest_window_hook;
    rt_guest_window_hook = fme_window_hook;
}

static void placeholder(CPU *c) {
    c->eax = 1;
}   // an unassigned opcode: does nothing, succeeds

static unsigned con_lines;
static int api_is_console(void);
static void print_query_result(uint16_t op, double result);
static double last_result;
static uint16_t last_op;
static unsigned last_calls;   // the last FME command run: for the autorun's @t
static void exec_tramp(CPU *c, uintptr_t ctx) {
    Cmd *cmd = (Cmd *)ctx;
    FMECall call = {ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(7), cmd->op, c};
    uint32_t res = ARG(6);
    double r = 0;
    if (res) r = rdsd(res);
    unsigned before = con_lines;
    int ok = cmd->fn(&call, &r);
    // Console-only fallback for queries with no native output. Never echo a
    // nested expression twice or send script results to the console in game.
    if (ok && res && before == con_lines && cmd->op >= 0x1400 && cmd->op < FME_OWN_BASE &&
        api_is_console()) print_query_result(cmd->op, r);
    if (res) wrsd(res, r);
    // The game remembers the last reference variable it resolved (per thread: script, index and variables at
    // +0x288 / +0x280 / +0x284 of the thread's block, the entry at +0x27c) and gives that entry again without looking
    // at the variable. `set ref to SomeCommand` with a command of ours changes the variable behind it, so the next
    // use of the variable would still get the old form: forget the remembered entry after every command.
    uint32_t slots = c->fsbase ? rds32(c->fsbase + 0x2c) : 0, blk = slots ? rds32(slots + 4 * rds32(0x0126fd98u)) : 0;
    if (blk) wrs32(blk + 0x288, 0);
    last_result = r;
    last_op = cmd->op;
    last_calls++;
    c->eax = ok ? 1 : 0;
}

// MenuMode 4: JIP LN NVSE's title-screen test. These are bytes in the game's menu-visibility table,
// indexed by menu ID (Loading, Start and HUDMain). The StartMenu object at 0x011daac0 is the pause
// menu, not the title screen, so testing its fields never identifies MenuMode 4 correctly.
int fme_is_main_menu(void) {
    uint32_t visibility = 0x011f308fu;
    return rds8(visibility + 0x3efu) && rds8(visibility + 0x3f5u) && rds8(visibility + 0x3ecu);
}

static void menumode_echo(CPU *c, uint32_t menu_type, double v) {
    if (!api_is_console()) return;
    uint32_t words[2];
    memcpy(words, &v, sizeof v);
    uint32_t a[4] = {0x01034da0u, menu_type, words[0], words[1]};
    guest_call(c, 0x00703c00u, 4, a);
}

static void menumode_cond_tramp(CPU *c) {
    uint32_t this_obj = ARG(0), menu_type = ARG(1), arg2 = ARG(2), res = ARG(3);
    if (menu_type == 4u) {
        double v = fme_is_main_menu() ? 1.0 : 0.0;
        if (res) wrsd(res, v);
        menumode_echo(c, 4u, v);
        c->eax = 1;
        return;
    }
    uint32_t a[4] = {this_obj, menu_type, arg2, res};
    c->eax = guest_call(c, 0x0059c380u, 4, a) & 0xffu;
}

static void menumode_exec_tramp(CPU *c) {
    uint32_t params = ARG(0), data = ARG(1), this_obj = ARG(2), cont = ARG(3), script = ARG(4), locals = ARG(5),
             res = ARG(6), offp = ARG(7);
    uint32_t mt = gcalloc(1, 4);
    uint32_t pa[8] = {params, data, offp, this_obj, cont, script, locals, mt};
    uint32_t ok = guest_call(c, FNV_PARSE_PARAMS, 8, pa) & 0xffu;
    uint32_t menu_type = rds32(mt);
    gfree(mt);
    if (!ok) {
        c->eax = 0;
        return;
    }
    if (menu_type == 4u) {
        double v = fme_is_main_menu() ? 1.0 : 0.0;
        if (res) wrsd(res, v);
        menumode_echo(c, 4u, v);
        c->eax = 1;
        return;
    }
    uint32_t ea[4] = {0, menu_type, 0, res};
    c->eax = guest_call(c, 0x0059c380u, 4, ea) & 0xffu;
}

// a host function the game can call as a command's (or a block type's) execute function
uint32_t fme_host_exec(FMEExecute fn, const char *name) {
    Cmd *cmd = calloc(1, sizeof *cmd);
    cmd->fn = fn;
    snprintf(cmd->owner, sizeof cmd->owner, "fme");
    return rt_host_fn_ctx(exec_tramp, (uintptr_t)cmd, name);
}

static void set_opcode_base(uint16_t base) {
    if (base < 0x1000 + FME_OLD_COUNT || base >= 0x1000 + FME_COUNT) {
        flog("%s: opcode base 0x%x out of range", cur_plugin, base);
        return;
    }
    next_opcode = base;
}

static uint16_t register_command(const FMECommand *d) {
    if (!ready || !d || !d->name || !d->execute) return 0;
    uint16_t op = d->opcode ? d->opcode : next_opcode;
    if (op < 0x1000 + FME_OLD_COUNT || op >= 0x1000 + FME_COUNT) {
        flog("%s: %s: opcode 0x%x out of range", cur_plugin, d->name, op);
        return 0;
    }
    uint32_t e = entry(op);
    if (rds32(e + E_EXEC) != placeholder_exec) {
        flog("%s: %s: opcode 0x%x already taken by %s", cur_plugin, d->name, op, (const char *)gp(rds32(e)));
        return 0;
    }
    Cmd *cmd = calloc(1, sizeof *cmd);
    cmd->fn = d->execute;
    cmd->op = op;
    snprintf(cmd->owner, sizeof cmd->owner, "%s", cur_plugin);
    uint32_t params = 0;
    if (d->nparams > 0) {
        params = gcalloc((uint32_t)d->nparams, 12);
        for (int i = 0; i < d->nparams; i++) {
            wrs32(params + 12 * i, gstrdup(d->params[i].name ? d->params[i].name : ""));
            wrs32(params + 12 * i + 4, d->params[i].type);
            wrs32(params + 12 * i + 8, d->params[i].optional ? 1 : 0);
        }
    }
    wrs32(e + E_NAME, gstrdup(d->name));
    wrs32(e + E_SHORT, gstrdup(d->short_name ? d->short_name : ""));
    wrs32(e + E_OPCODE, op);
    wrs32(e + E_DESC, gstrdup(d->description ? d->description : ""));
    wrs16(e + E_NEEDSREF, d->needs_ref ? 1 : 0);
    wrs16(e + E_NPARAMS, (uint16_t)(d->nparams > 0 ? d->nparams : 0));
    wrs32(e + E_PARAMS, params);
    wrs32(e + E_EXEC, rt_host_fn_ctx(exec_tramp, (uintptr_t)cmd, d->name));
    wrs32(e + E_PARSE, default_parse);
    wrs32(e + E_COND, 0);
    wrs32(e + E_FLAGS, 0);
    if (!d->opcode) next_opcode = op + 1;
    ncmds++;
    return op;
}

int fme_args_any_form;
static int extract_args(const FMECall *call, FMEArg *out, int n) {
    CPU *c = call->cpu ? call->cpu : rt_cpu();
    if (n < 0 || n > 26) return 0;   // the most parameters a command has (NVSE's format-string commands: 21+)
    // how many arguments the script gave: the compiled line starts with their count. The game's reader writes that
    // many, so it gets a buffer for each even when the command asked for fewer
    uint32_t start_off = call->opcode_offset_ptr ? rds32(call->opcode_offset_ptr) : 0;
    uint16_t raw_n =
        call->script_data && call->opcode_offset_ptr ? rds16(call->script_data + start_off) : (uint16_t)n;
    int whole_expr = (call->script_data && call->opcode_offset_ptr && raw_n == 0xFFFF);
    int given = whole_expr ? (int)rds8(call->script_data + start_off + 2) : (int)(int16_t)raw_n;
    int m = given > n ? (given > 26 ? 26 : given) : n;
    uint32_t buf = m ? gcalloc((uint32_t)m, 512) : 0;
    // A script-variable parameter (type 0x2d, NVSE's: the command gets the variable itself, to write to) is not something
    // the game's reader knows. It is read as an integer through a copy of the parameter table, and the variable is
    // found afterwards from the compiled argument ('s' / 'f' + the variable's index).
    uint32_t params_used = call->params, params_copy = 0;
    int has_var = 0;
    for (int i = 0; call->params && i < m; i++)
        if (rds32(call->params + 12 * i + 4) == 0x2d) has_var = 1;
    // fme_args_any_form (set by a command for its own read, cleared here): object parameters (type 3) are read as
    // any form (0x3d), the way NVSE's own argument reader takes whatever form a variable holds
    int any = fme_args_any_form;
    fme_args_any_form = 0;
    if (any)
        for (int i = 0; call->params && i < m; i++)
            if (rds32(call->params + 12 * i + 4) == 3) has_var = 1;
    if (has_var) {
        params_copy = gcalloc((uint32_t)m, 12);
        for (int i = 0; i < m; i++) {
            wrs32(params_copy + 12 * i, rds32(call->params + 12 * i));
            uint32_t t0 = rds32(call->params + 12 * i + 4);
            wrs32(params_copy + 12 * i + 4, t0 == 0x2d ? 1 : any && t0 == 3 ? 0x3d : t0);
            wrs32(params_copy + 12 * i + 8, rds32(call->params + 12 * i + 8));
        }
        params_used = params_copy;
    }
    uint32_t a[7 + 26] = {params_used,    call->script_data,    call->opcode_offset_ptr,
                          call->this_obj, call->containing_obj, call->script,
                          call->locals};
    for (int i = 0; i < m; i++)
        a[7 + i] = buf + 512u * i;
    static int trace = -1;
    if (trace < 0) trace = getenv("FME_TRACE_ARGS") != NULL;
    if (trace) {
        uint32_t o = call->opcode_offset_ptr ? rds32(call->opcode_offset_ptr) : 0;
        flog("args: op %04x script %08X data %08x off %u locals %08x n %d given %d: %02x %02x %02x %02x %02x %02x",
             call->opcode, call->script ? rds32(call->script + 0xc) : 0, call->script_data, o, call->locals, n, given,
             rds8(call->script_data + o + 2), rds8(call->script_data + o + 3), rds8(call->script_data + o + 4),
             rds8(call->script_data + o + 5), rds8(call->script_data + o + 6), rds8(call->script_data + o + 7));
    }
    int ok = guest_call(c, FNV_PARSE_PARAMS, 7 + m, a) & 0xff;
    for (int i = 0; i < n && ok; i++) {
        uint32_t t = call->params ? rds32(call->params + 12 * i + 4) : 0, s = buf + 512u * i;
        memset(&out[i], 0, sizeof out[i]);
        out[i].type = i < given ? t : FME_PARAM_ABSENT;
        if (i >= given) continue;
        if (t == FME_PARAM_STRING)
            snprintf(out[i].s, sizeof out[i].s, "%s", (const char *)gp(s));
        else if (t == FME_PARAM_FLOAT)
            out[i].f = rdsf(s);
        else if (t == 0x2c)
            out[i].f = (float)rdsd(s);   // a double
        else if (t == FME_PARAM_AXIS) {
            out[i].s[0] = (char)rds8(s);
            out[i].u = rds8(s);
        } else
            out[i].u = rds32(s);
    }
    if (buf) gfree(buf);
    if (params_copy) gfree(params_copy);
    // Float arguments once more at full precision. The game's reader hands them over as 32-bit floats, which cannot hold
    // a form id above 0x00FFFFFF (a created form, FFxxxxxx, printed with %i or %n). Walk the compiled arguments while
    // they are plain ones: a string (length, text), a number ('n' + 4 bytes, 'z' + 8), a local ('s' / 'f' + index).
    for (int i = 0; i < n && ok; i++)
        out[i].d = out[i].f;
    if (ok && call->script_data && call->opcode_offset_ptr && call->params) {
        uint32_t p = call->script_data + start_off + (whole_expr ? 3u : 2u);
        for (int i = 0; i < n && i < given; i++) {
            uint32_t t = rds32(call->params + 12 * i + 4);
            if (whole_expr) {
                uint16_t elen = rds16(p);
                if (elen < 2) break;
                if (t == 0x2d) {
                    extern uint32_t fme_var_args[32];
                    out[i].u = i < 32 ? fme_var_args[i] : 0;
                } else if (t == FME_PARAM_FLOAT) {
                    extern double fme_num_args[32];
                    extern uint8_t fme_num_args_set[32];
                    if (i < 32 && fme_num_args_set[i] && (float)fme_num_args[i] == out[i].f)
                        out[i].d = fme_num_args[i];
                }
                p += elen;
                continue;
            }
            if (t == FME_PARAM_STRING) {
                p += 2u + rds16(p);
                continue;
            }
            if (t == 0x2d) {   // a script variable: hand over the variable (its value is at +8)
                uint8_t tg = rds8(p);
                out[i].u = 0;
                if (tg == 0xFF && rds8(p + 1) == 0xFF) {
                    uint32_t fme_eval_var_at(const FMECall *, uint32_t);
                    out[i].u = fme_eval_var_at(call, p + 2 - call->script_data);
                    p += 2u + rds16(p + 2);
                    continue;
                }
                if ((tg == 's' || tg == 'f') && call->locals) {
                    uint32_t id = rds16(p + 1);
                    for (uint32_t node = rds32(call->locals + 0xc); node; node = rds32(node + 4)) {
                        uint32_t v = rds32(node);
                        if (v && rds32(v) == id) {
                            out[i].u = v;
                            break;
                        }
                    }
                    p += 3;
                    continue;
                }
                break;
            }
            if (t != FME_PARAM_FLOAT && t != 1) break;   // 1: an integer, same encodings
            uint8_t tag = rds8(p);
            if (tag == 'n') {
                p += 5;
                continue;
            }
            if (tag == 'z') {
                if (t == FME_PARAM_FLOAT) out[i].d = rdsd(p + 1);
                p += 9;
                continue;
            }
            if (tag == 's' || tag == 'f') {
                if (t == FME_PARAM_FLOAT && call->locals) {
                    uint32_t id = rds16(p + 1);
                    for (uint32_t node = rds32(call->locals + 0xc); node; node = rds32(node + 4)) {
                        uint32_t v = rds32(node);
                        if (v && rds32(v) == id) {
                            double d = rdsd(v + 8);
                            if ((float)d == out[i].f) out[i].d = d;
                            break;
                        }
                    }
                }
                p += 3;
                continue;
            }
            if (tag == 0xFF && rds8(p + 1) == 0xFF) {   // an expression argument: the expander kept its value
                extern double fme_num_args[32];
                extern uint8_t fme_num_args_set[32];
                if (t == FME_PARAM_FLOAT && i < 32 && fme_num_args_set[i] && (float)fme_num_args[i] == out[i].f)
                    out[i].d = fme_num_args[i];
                p += 2u + rds16(p + 2);
                continue;
            }
            if (trace)
                flog("args: float argument %d not re-read: bytes %02x %02x %02x %02x %02x %02x, value %g", i, rds8(p),
                     rds8(p + 1), rds8(p + 2), rds8(p + 3), rds8(p + 4), rds8(p + 5), (double)out[i].f);
            break;
        }
    }
    return ok;
}

static void *api_g2h(uint32_t g) {
    return gp(g);
}
static uint32_t api_h2g(const void *h) {
    return hg(h);
}
static uint32_t api_call(uint32_t addr, int n, const uint32_t *a) {
    return guest_call(rt_cpu(), addr, n, a);
}
static uint32_t api_call_this(uint32_t addr, uint32_t th, int n, const uint32_t *a) {
    CPU *c = rt_cpu();
    uint32_t ecx = c->ecx;
    c->ecx = th;
    uint32_t r = guest_call(c, addr, n, a);
    c->ecx = ecx;
    return r;
}
static uint32_t api_lookup_form(uint32_t id) {
    return guest_call(rt_cpu(), FNV_LOOKUP_FORM, 1, &id);
}
static void api_console_print(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    static int echo = -1;
    if (echo < 0) echo = getenv("FME_ECHO_LOG") != NULL;
    if (echo) flog("console: %s", b);   // FME_ECHO_LOG: console output in the log too (testing)
    CPU *c = rt_cpu();
    uint32_t one = 1, con = guest_call(c, FNV_CONSOLE, 1, &one);
    if (!con) {
        flog("console: %s", b);
        return;
    }
    uint32_t s = gstrdup(b), va = gmalloc(4), fmt_s = gstrdup("%s");
    wrs32(va, s);
    uint32_t a[2] = {fmt_s, va};
    api_call_this(FNV_CONSOLE_PRINT, con, 2, a);
    gfree(s);
    gfree(va);
    gfree(fmt_s);
}

static int api_is_console(void) {
    uint32_t teb = rt_thread()->teb;
    if (!teb) return 0;
    uint32_t slots = rds32(teb + 0x2c);
    if (!slots) return 0;
    uint32_t block = rds32(slots + 4 * rds32(FNV_TLS_INDEX));
    if (!block) return 0;
    return rds8(block + FNV_TLS_ECHO) != 0;
}

static void print_query_result(uint16_t op, double result) {
    int fme_nvse_ret_type(uint16_t);
    const char *fme_str_get(uint32_t);
    uint32_t addr = rds32(entry(op) + E_NAME);
    if (!addr) return;
    const char *name = gp(addr);
    if (strncasecmp(name, "Get", 3) && strncasecmp(name, "Is", 2) && strncasecmp(name, "Has", 3)) return;
    int kind = fme_nvse_ret_type(op);
    if (kind == 1) {
        uint32_t id;
        memcpy(&id, &result, sizeof id);
        api_console_print("%s >> %08X", name, id);
    } else if (kind == 2 && result >= 0 && result <= UINT32_MAX) {
        const char *s = fme_str_get((uint32_t)result);
        api_console_print("%s >> %s", name, s ? s : "");
    } else if (kind == 3) api_console_print("%s >> array %.0f", name, result);
    else api_console_print("%s >> %.9g", name, result);
}

int fme_console_echo(int set, int value) {   // the exe's bConsoleEcho for this thread
    uint32_t teb = rt_thread()->teb;
    if (!teb) return 0;
    uint32_t slots = rds32(teb + 0x2c);
    if (!slots) return 0;
    uint32_t block = rds32(slots + 4 * rds32(FNV_TLS_INDEX));
    if (!block) return 0;
    if (set) wrs8(block + FNV_TLS_ECHO, value ? 1 : 0);
    return rds8(block + FNV_TLS_ECHO) != 0;
}

static const FMEInterface api = {
    FME_VERSION,   0x0104000C, set_opcode_base, register_command, extract_args,      api_g2h, api_h2g,        api_call,
    api_call_this, gmalloc,    gfree,           api_lookup_form,  api_console_print, flog,    api_is_console,
};

#ifdef TEST_VNV
static const FMEInterface *test_api;
void fme_test_set_api(const FMEInterface *a) { test_api = a; }
void fme_test_set_command(uint16_t op, uint32_t name, uint16_t nparams, uint32_t params, uint32_t exec) {
    if (op < 0x1000 || op >= 0x1000 + FME_COUNT) return;
    ready = 1;
    uint32_t e = entry(op);
    memset(gp(e), 0, FME_ENTRY);
    wrs32(e + E_NAME, name);
    wrs32(e + E_OPCODE, op);
    wrs16(e + E_NPARAMS, nparams);
    wrs32(e + E_PARAMS, params);
    wrs32(e + E_EXEC, exec);
}
#endif
const FMEInterface *fme_api(void) {
#ifdef TEST_VNV
    if (test_api) return test_api;
#endif
    return &api;
}
int fme_command_entry(uint16_t op, uint32_t *params,
                      uint32_t *exec) {   // any script command: its parameter list and code
    if (!ready || op < 0x1000 || op >= 0x1000 + FME_COUNT) return 0;
    uint32_t e = entry(op);
    *params = rds32(e + E_PARAMS);
    *exec = rds32(e + E_EXEC);
    return *exec != 0 && *exec != placeholder_exec;
}

// Every console line the game prints (MenuConsole::PrintLine entry, hooks.txt), to the log with FME_ECHO_LOG:
// script errors and command output while testing. A small printf over the guest's va_list.
static void guest_format(char *out, size_t n, const char *fmt, uint32_t va) {
    size_t o = 0;
    if (va < 0x10000) {
        snprintf(out, n, "%s", fmt);
        return;
    }   // no argument list
    for (const char *f = fmt; *f && o + 64 < n; f++) {
        if (*f != '%') {
            out[o++] = *f;
            continue;
        }
        char spec[16] = "%";
        int s = 1;
        f++;
        while (*f && strchr("0123456789.-+ #lh", *f) && s < 12)
            spec[s++] = *f++;
        char cv = *f;
        spec[s++] = cv;
        spec[s] = 0;
        char b[600] = "";
        switch (cv) {
        case 's': {
            uint32_t p = rds32(va);
            va += 4;
            const char *t = p >= 0x10000 ? gp(p) : NULL;
            snprintf(b, sizeof b, "%s", t ? t : "(null)");
            break;
        }
        case 'd':
        case 'i':
            snprintf(b, sizeof b, "%d", (int)rds32(va));
            va += 4;
            break;
        case 'u':
            snprintf(b, sizeof b, "%u", rds32(va));
            va += 4;
            break;
        case 'x':
        case 'X':
            snprintf(b, sizeof b, cv == 'x' ? "%x" : "%X", rds32(va));
            va += 4;
            break;
        case 'c':
            snprintf(b, sizeof b, "%c", (char)rds32(va));
            va += 4;
            break;
        case 'f':
        case 'g':
        case 'e':
        case 'F':
        case 'G':
        case 'E': {
            double d = rdsd(va);
            va += 8;
            snprintf(b, sizeof b, spec, d);
            break;
        }
        case '%': snprintf(b, sizeof b, "%%"); break;
        case 0: f--; break;
        default: snprintf(b, sizeof b, "%s", spec); break;
        }
        size_t bl = strlen(b);
        if (o + bl + 1 >= n) break;
        memcpy(out + o, b, bl);
        o += bl;
    }
    out[o] = 0;
}
static int echo_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("FME_ECHO_LOG") != NULL;
    return on;
}
static char con_last[1024];
static int
    script_echo;   // an @script test running: what it prints goes to the log   // the last console line, for the autorun's @t (game commands)
void fme_console_line(CPU *c) {   // MenuConsole::PrintLine(fmt, va_list)
    if (rds32(c->esp + 4) < 0x10000) return;
    const char *fmt = gp(rds32(c->esp + 4));
    char out[1024];
    guest_format(out, sizeof out, fmt, rds32(c->esp + 8));
    snprintf(con_last, sizeof con_last, "%s", out);
    con_lines++;
    if (script_echo) flog("S | %s", out);
    if (!echo_log()) return;
    flog("game console: %s", out);
}
// the game's DebugLog(fmt, ...) (0x703c00, entry): what its script functions print in console mode ("GetItemCount
// >> 3.00"); it doesn't reach MenuConsole::PrintLine while the console is closed. Kept for the autorun's @t.
void fme_debug_log(CPU *c) {
    if (rds32(c->esp + 4) < 0x10000) return;
    const char *fmt = gp(rds32(c->esp + 4));
    char out[1024];
    guest_format(out, sizeof out, fmt, c->esp + 8);
    snprintf(con_last, sizeof con_last, "%s", out);
    con_lines++;
    if (script_echo) flog("S | %s", out);
    if (echo_log()) flog("game debug log: %s", out);
}
// the game's own warnings (Warning(fmt, ...), cdecl) and script run errors (fmt in the second argument), same switch
void fme_game_warning(CPU *c) {
    if (!echo_log()) return;
    if (rds32(c->esp + 4) < 0x10000) return;
    const char *fmt = gp(rds32(c->esp + 4));
    char out[1024];
    guest_format(out, sizeof out, fmt, c->esp + 8);
    if (!strncmp(out, "SCRIPTS:", 8)) {
        extern uint32_t fme_last_script;
        uint32_t ls = fme_last_script, q = ls >= 0x10000 ? rds32(ls + 0x40) : 0,
                 tx = ls >= 0x10000 ? rds32(ls + 0x2c) : 0;
        if (q >= 0x10000 && getenv("FME_TRACE_LOCALS")) {
            uint32_t el = rds32(q + 0x5c);
            char ids[1500];
            int o2 = 0, k2 = 0;
            for (uint32_t node = el > 0x10000 ? rds32(el + 0xc) : 0; node && o2 < 1480 && k2 < 300;
                 node = rds32(node + 4)) {
                uint32_t v = rds32(node);
                if (v) {
                    o2 += snprintf(ids + o2, sizeof ids - (size_t)o2, "%x ", rds32(v));
                    k2++;
                } else
                    o2 += snprintf(ids + o2, sizeof ids - (size_t)o2, "(null) ");
            }
            flog("  the quest's variable list %08X now (%d): %s", el, k2, ids);
        }
        flog("game warning: %s [script %08X at %08X type %u, %u bytes, %u variables, quest %08X, text: %.60s]", out,
             ls >= 0x10000 ? rds32(ls + 0xc) : 0, ls, ls >= 0x10000 ? rds8(ls + 4) : 0,
             ls >= 0x10000 ? rds32(ls + 0x20) : 0, ls >= 0x10000 ? rds32(ls + 0x18) : 0,
             q >= 0x10000 ? rds32(q + 0xc) : 0, tx >= 0x10000 ? (const char *)gp(tx) : "");
        return;
    }
    flog("game warning: %s", out);
}
void fme_script_error(CPU *c) {
    if (!echo_log()) return;
    if (rds32(c->esp + 8) < 0x10000) return;
    const char *fmt = gp(rds32(c->esp + 8));
    char out[1024];
    guest_format(out, sizeof out, fmt, c->esp + 12);
    flog("script error: %s", out);
}
// ScriptCompiler::ScriptError(state, fmt, ...) (0x5aea90, entry, cdecl): the first error of a compile is kept, with the
// source line it was raised on, so a failed source compile can say why (fme_compile_error_text; cleared before a compile)
static char compile_error[768];
void fme_compile_error_clear(void) {
    compile_error[0] = 0;
}
const char *fme_compile_error_text(void) {
    return compile_error;
}
void fme_compile_error(CPU *c) {
    if (compile_error[0] || rds32(c->esp + 8) < 0x10000) return;
    char msg[400];
    guest_format(msg, sizeof msg, gp(rds32(c->esp + 8)), c->esp + 12);
    uint32_t st = rds32(c->esp + 4), text = st >= 0x10000 ? rds32(st) : 0, off = text ? rds32(st + 4) : 0;
    char line[240] = "";
    int ln = 0;
    if (text >= 0x10000) {
        const char *t = gp(text);
        size_t len = strnlen(t, 0x100000);
        if (off > len) off = (uint32_t)len;
        uint32_t e = off;
        while (e > 0 && (t[e - 1] == '\n' || t[e - 1] == '\r'))
            e--;
        uint32_t b = e;
        while (b > 0 && t[b - 1] != '\n')
            b--;
        for (uint32_t i = 0; i < b; i++)
            if (t[i] == '\n') ln++;
        snprintf(line, sizeof line, "%.*s", (int)(e - b > 200 ? 200 : e - b), t + b);
        for (char *q = line; *q; q++)
            if (*q == '\t') *q = ' ';
    }
    snprintf(compile_error, sizeof compile_error, "%s  [line %d: %s]", msg, ln + 1, line);
}
void fme_script_run(CPU *c) {   // ScriptRunner::Run(script, ...): the first few runs of scripts FME compiled
    {
        void fme_script_runner(CPU *);
        fme_script_runner(c);
    }   // fme_expr.c: which runner runs which script
    extern uint32_t fme_watch_script;
    static int n;
    if (echo_log() && fme_watch_script && rds32(c->esp + 4) == fme_watch_script && n++ < 3)
        flog("script runner: entering the compiled source script (locals %08x)", rds32(c->esp + 12));
}
// a console command made a script command at op (NVSE does this for a handful): its entry, copied
#define FNV_CONSOLE_TABLE 0x0118e8e0u
#define FNV_CONSOLE_COUNT 0xcdu
int fme_import_console(uint16_t op, const char *name) {
    if (op < 0x1000 + FME_OLD_COUNT || op >= 0x1000 + FME_COUNT) return 0;
    for (uint32_t i = 0; i < FNV_CONSOLE_COUNT; i++) {
        uint32_t c = FNV_CONSOLE_TABLE + i * FME_ENTRY;
        const char *n = gp(rds32(c));
        if (n && !strcasecmp(n, name)) {
            memcpy(gp(entry(op)), gp(c), FME_ENTRY);
            wrs32(entry(op) + E_OPCODE, op);
            ncmds++;
            return 1;
        }
    }
    return 0;
}
void fme_nvse_init(void);   // fme_nvse.c: NVSE's commands at NVSE's opcodes
// a script command or console command of this name (case-insensitive), long or short
int fme_command_opcode(const char *name) {   // an extension command's opcode by name, 0 if none
    if (!ready || !name || !*name) return 0;
    for (uint32_t i = 0x400; i < FME_COUNT; i++) {
        uint32_t e = FME_TABLE + i * FME_ENTRY;
        const char *n = gp(rds32(e + E_NAME)), *s = gp(rds32(e + E_SHORT));
        if ((n && *n && !strcasecmp(n, name)) || (s && *s && !strcasecmp(s, name))) return (int)(0x1000 + i);
    }
    return 0;
}
int fme_is_command(const char *name) {
    if (!ready || !name || !*name) return 0;
    for (uint32_t i = 0; i < FME_COUNT; i++) {
        uint32_t e = FME_TABLE + i * FME_ENTRY;
        const char *n = gp(rds32(e + E_NAME)), *s = gp(rds32(e + E_SHORT));
        if ((n && *n && !strcasecmp(n, name)) || (s && *s && !strcasecmp(s, name))) return 1;
    }
    for (uint32_t i = 0; i < 0xcd; i++) {
        uint32_t e = 0x0118e8e0u + i * FME_ENTRY;
        const char *n = gp(rds32(e + E_NAME)), *s = gp(rds32(e + E_SHORT));
        if ((n && *n && !strcasecmp(n, name)) || (s && *s && !strcasecmp(s, name))) return 1;
    }
    return 0;
}

// Running a console line from the host, the way the console's "bat" command runs each line of a batch file: a
// temporary Script with the line as its text, compiled with the console's compiler and run.
#define FNV_SCRIPT_CTOR 0x005aa0f0u   // Script::Script (thiscall)
#define FNV_SCRIPT_DTOR 0x005aa1a0u   // Script::~Script (thiscall)
#define FNV_SCRIPT_TEXT 0x005abe50u   // Script::SetText(text) (thiscall)
#define FNV_SCRIPT_RUN 0x005ac400u    // Script::CompileAndRun(compiler, compilerIndex, ref) (thiscall)
#define FNV_FORM_NOSAVE 0x00484490u   // TESForm::NotifySaveLoadGameOfFormChange: the temporary isn't saved
#define SCRIPT_SIZE 0x54u
int fme_console_run(const char *line) {
    CPU *c = rt_cpu();
    uint32_t one = 1, con = guest_call(c, FNV_CONSOLE, 1, &one);
    if (!con || !rds32(con)) return 0;
    uint32_t s = gcalloc(1, SCRIPT_SIZE), t = gstrdup(line);
    api_call_this(FNV_SCRIPT_CTOR, s, 0, NULL);
    api_call_this(FNV_FORM_NOSAVE, s, 0, NULL);
    api_call_this(FNV_SCRIPT_TEXT, s, 1, &t);
    uint32_t a[3] = {rds32(con), 1, 0};   // the console's compiler, COMPILER_NAME_SYSTEM_WINDOW_COMPILER, no reference
    api_call_this(FNV_SCRIPT_RUN, s, 3, a);
    uint32_t n = rds32(s + 0x20), data = rds32(s + 0x30);
    if (getenv("FME_DUMP_COMPILED")) {   // the bytecode the line compiled to (for hand-built plugin scripts)
        char hex[2048] = "";
        size_t o = 0;
        for (uint32_t i = 0; i < n && data && o + 3 < sizeof hex; i++)
            o += snprintf(hex + o, sizeof hex - o, "%02x", rds8(data + i));
        flog("compiled \"%s\": %u bytes %s", line, n, hex);
    }
    api_call_this(FNV_SCRIPT_DTOR, s, 0, NULL);
    gfree(s);
    gfree(t);
    return n != 0;
}

// The newest save's name (without .fos), for "@latest"
static int latest_save(char *out, size_t n) {
    char dir[1300];
    rt_host_path("C:\\Users\\Player\\Documents\\My Games\\FalloutNV\\Saves", dir, sizeof dir);
    DIR *d = opendir(dir);
    if (!d) {
        flog("autorun: no save folder %s", dir);
        return 0;
    }
    struct dirent *de;
    time_t best = 0;
    out[0] = 0;
    while ((de = readdir(d))) {
        size_t l = strlen(de->d_name);
        if (l < 5 || strcasecmp(de->d_name + l - 4, ".fos")) continue;
        char p[1600];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        if (stat(p, &st) == 0 && st.st_mtime > best) {
            best = st.st_mtime;
            snprintf(out, n, "%.*s", (int)(l - 4), de->d_name);
        }
    }
    closedir(d);
    return out[0] != 0;
}

// Every frame (Main::OnIdle_PollControls, hooks.txt). FME_AUTORUN="step;step;...", for testing without a keyboard:
// console lines, "@wait N" (frames), "@latest" (load the newest save), "@shot" (the back buffer to RT_SHOT_DIR, as
// bb.req does). It starts after FME_AUTORUN_FRAME frames (default 600, the main menu being up by then).
void (*fme_on_autoload)(void);   // the host may set this: called when the autorun's "@latest" starts loading a save
void fme_frame(CPU *c) {
    static unsigned frame, wait_until;
    static int done, step;
    static char buf[4096];
    static char *steps[8192];
    static int nsteps;
    frame++;
    if (frame == 300) {
        void fme_compile_sources(void);
        CPU saved = *c;
        void fme_load_native_fixes(void);
        fme_load_native_fixes();
        fme_compile_sources();
        void fme_script_runner_init(void);
        fme_script_runner_init();   // JIP's script runner files (fme_expr.c)
        *c = saved;
    }   // mods' source scripts
    if (ready && frame > 300) {
        void fme_events_frame(void);
        CPU saved = *c;
        fme_events_frame();
        void fme_knvse_frame(void);
        fme_knvse_frame();   // kNVSE's text keys, polled conditions and events (fme_knvse.c)
        *c = saved;
    }
    if (done || !ready) return;
    if (!nsteps) {
        const char *run = getenv("FME_AUTORUN"), *file = getenv("FME_AUTORUN_FILE");
        static char *big;
        if (file && !big) {   // the steps one a line in a file (as many as needed)
            FILE *f = fopen(file, "r");
            if (!f) flog("autorun: can't open %s", file);
            if (f) {
                fseek(f, 0, SEEK_END);
                long n = ftell(f);
                fseek(f, 0, SEEK_SET);
                big = malloc((size_t)n + 1);
                n = (long)fread(big, 1, (size_t)n, f);
                big[n] = 0;
                fclose(f);
                for (char *p = big; *p; p++)
                    if (*p == '\n') *p = ';';
            }
        }
        if (!run && !big) {
            done = 1;
            return;
        }
        const char *at = getenv("FME_AUTORUN_FRAME");
        wait_until = at ? (unsigned)atoi(at) : 600u;
        snprintf(buf, sizeof buf, "%s", run ? run : "");
        for (char *save = NULL, *t = strtok_r(big ? big : buf, ";", &save); t && nsteps < 8192;
             t = strtok_r(NULL, ";", &save)) {
            while (*t == ' ')
                t++;
            if (*t) steps[nsteps++] = t;
        }
        if (!nsteps) {
            done = 1;
            return;
        }
        flog("autorun: %d steps%s%s, from frame %u (now %u)", nsteps, file ? " from " : "", file ? file : "",
             wait_until, frame);
    }
    if (frame < wait_until) return;
    CPU saved = *c;   // at the hooked function's entry: everything as it was afterwards (ecx is its this)
    while (step < nsteps && frame >= wait_until) {
        char *t = steps[step++];
        if (!strncmp(t, "@keydown", 8) ||
            !strncmp(t, "@keyup", 6)) {   // a key held or let go, as the key handlers see it
            void fme_fake_key(int, int);
            int down = t[4] == 'd';
            fme_fake_key(atoi(t + (down ? 8 : 6)), down);
            flog("autorun: %s", t);
            continue;
        }
        if (!strncmp(t, "@wait", 5)) {
            wait_until = frame + (unsigned)atoi(t + 5);
            flog("autorun: wait %s frames", t + 5);
            break;
        }
        if (!strncmp(t, "@compare ", 9)) {
            void fme_compare_scripts(const char *);
            CPU s2 = *c;
            fme_compare_scripts(t + 9);
            *c = s2;
            continue;
        }
        if (!strncmp(t, "@script ",
                     8)) {   // a test script from a file: compiled, run as a function, what it prints logged
            uint32_t fme_script_from_source(const char *src);
            double fme_run_function_script(uint32_t s);
            FILE *f = fopen(t + 8, "rb");
            char *src = NULL;
            long n = 0;
            if (f) {
                fseek(f, 0, SEEK_END);
                n = ftell(f);
                fseek(f, 0, SEEK_SET);
                src = calloc(1, (size_t)n + 1);
                n = (long)fread(src, 1, (size_t)n, f);
                fclose(f);
            }
            if (!src) {
                flog("S %s: can't read it", t + 8);
                continue;
            }
            CPU s2 = *c;
            uint32_t sc = fme_script_from_source(src);
            free(src);
            if (!sc)
                flog("S %s: didn't compile: %s", t + 8, fme_compile_error_text());
            else {
                flog("S %s: compiled, %u bytes", t + 8, rds32(sc + 0x20));
                script_echo = 1;
                fme_run_function_script(sc);
                script_echo = 0;
                flog("S %s: done", t + 8);
            }
            *c = s2;
            continue;
        }
        if (!strcmp(t, "@shot")) {
            const char *dir = getenv("RT_SHOT_DIR");
            if (dir) {
                char p[1100];
                snprintf(p, sizeof p, "%s/bb.req", dir);
                FILE *f = fopen(p, "w");
                if (f) fclose(f);
            }
            flog("autorun: screenshot requested");
            wait_until = frame + 40;
            break;   // the renderer looks for it every 30 frames
        }
        char line[1100];
        if (!strncmp(
                t, "@t ",
                3)) {   // a test line: the command run from the console, its result logged ("$r" in the line: the last result)
            int fme_nvse_ret_type(uint16_t op);
            const char *fme_str_get(uint32_t id);
            static double prev;
            char tl[1100];
            size_t o = 0;
            static double prev_s;     // "$s": the last string a test line made
            static uint32_t prev_f;   // "$f": the last form a test line returned, as a form ID
            static double res[8192];
            static uint8_t rtype[8192];
            static int tn;   // every test line's result, for "$[n]"
            for (const char *p = t + 3; *p && o + 40 < sizeof tl; p++) {
                if (p[0] == '$' && (p[1] == 'r' || p[1] == 's')) {
                    o += (size_t)snprintf(tl + o, sizeof tl - o, "%.0f", p[1] == 's' ? prev_s : prev);
                    p++;
                } else if (p[0] == '$' && p[1] == 'f') {
                    o += (size_t)snprintf(tl + o, sizeof tl - o, "%08X", prev_f);
                    p++;
                } else if (p[0] == '$' &&
                           p[1] == '[') {   // "$[n]": the result of test line n (counted from 0), a form as its ID
                    int k = atoi(p + 2);
                    while (*p && *p != ']')
                        p++;
                    if (k >= 0 && k < tn) {
                        if (rtype[k] == 1) {
                            uint32_t id;
                            memcpy(&id, &res[k], 4);
                            o += (size_t)snprintf(tl + o, sizeof tl - o, "%08X", id);
                        } else
                            o += (size_t)snprintf(tl + o, sizeof tl - o, "%.9g", res[k]);
                    }
                    if (!*p) break;
                } else
                    tl[o++] = *p;
            }
            tl[o] = 0;
            unsigned before = last_calls, lines = con_lines;
            int ok = fme_console_run(tl);
            if (!ok)
                rt_log("[fme] T %s = (didn't compile)", tl);
            else if (last_calls ==
                     before) {   // a game command: its answer as the console printed it ("GetItemCount >> 3.00")
                const char *g = con_lines != lines ? strstr(con_last, ">>") : NULL;
                if (g) {
                    prev = atof(g + 2);
                    rt_log("[fme] T %s = %.9g", tl, prev);
                } else
                    rt_log("[fme] T %s = (no FME command ran)", tl);
            } else {
                uint32_t lo;
                memcpy(&lo, &last_result, 4);
                int rt = fme_nvse_ret_type(last_op);
                const char *sv = rt == 2 ? fme_str_get((uint32_t)last_result) : NULL;
                if (rt == 2) {
                    rt_log("[fme] T %s = \"%s\"", tl, sv ? sv : "(no string)");
                    prev_s = last_result;
                } else if (rt == 1) {
                    rt_log("[fme] T %s = form %08X", tl, lo);
                    prev_f = lo;
                } else
                    rt_log("[fme] T %s = %.9g", tl, last_result);
                prev = last_result;
                if (tn < 8192) {
                    res[tn] = last_result;
                    rtype[tn] = (uint8_t)rt;
                }
            }
            if (tn < 8192 && (!ok || last_calls == before)) {
                res[tn] = prev;
                rtype[tn] = 0;
            }
            tn++;
            continue;
        }
        if (!strcmp(t, "@latest")) {
            char name[600];
            if (!latest_save(name, sizeof name)) continue;
            snprintf(line, sizeof line, "load \"%s\"", name);
            if (fme_on_autoload) fme_on_autoload();
        } else
            snprintf(line, sizeof line, "%s", t);
        flog("autorun: %s -> %s", line, fme_console_run(line) ? "ran" : "didn't compile");
    }
    if (step >= nsteps) done = 1;
    *c = saved;
}

// FME's own commands
static int cmd_version(const FMECall *c, double *r) {
    (void)c;
    *r = FME_VERSION;
    if (api_is_console()) api_console_print("FME version >> %d", FME_VERSION);
    return 1;
}
static int cmd_print(const FMECall *c, double *r) {
    FMEArg a[1];
    (void)r;
    if (!api.extract_args(c, a, 1)) return 1;
    api.console_print("%s", a[0].s);
    return 1;
}
static const FMEParam p_string[] = {{"string", FME_PARAM_STRING, 0}};
// FMEDump formID bytes: a form's memory to the log (mapping layouts)
static int cmd_dump(const FMECall *c, double *r) {
    FMEArg a[2];
    (void)r;
    if (!api.extract_args(c, a, 2)) return 1;
    // formID 0: the player's cell; 1: the player
    uint32_t pl = rds32(0x011dea3cu);
    uint32_t f = a[0].u == 0   ? (pl ? rds32(pl + 0x40) : 0)
                 : a[0].u == 1 ? pl
                               : api_lookup_form(a[0].u),
             n = a[1].u > 0x800 ? 0x800 : a[1].u;
    if (!f) {
        flog("dump %08x: no form", a[0].u);
        return 1;
    }
    for (uint32_t o = 0; o < n; o += 32) {
        char line[160];
        int k = snprintf(line, sizeof line, "dump %08x +%03x:", a[0].u, o);
        for (uint32_t i = 0; i < 32 && o + i < n; i += 4)
            k += snprintf(line + k, sizeof line - k, " %08x", rds32(f + o + i));
        flog("%s", line);
    }
    if (getenv("FME_DUMP_FOLLOW")) {   // what the form's heap pointers lead to, two levels
        uint32_t q[64];
        int nq = 0, lvl1;
        for (uint32_t o = 0x18; o < n; o += 4) {
            uint32_t p = rds32(f + o);
            if (p >= 0x20000000u && p < 0x90000000u && !(p & 3) && nq < 24) q[nq++] = p;
        }
        lvl1 = nq;
        for (int i = 0; i < nq; i++) {
            char line[200];
            int k = snprintf(line, sizeof line, "  -> %08x:", q[i]);
            for (uint32_t j = 0; j < 32; j += 4) {
                uint32_t w = rds32(q[i] + j);
                k += snprintf(line + k, sizeof line - k, " %08x", w);
                if (i < lvl1 && w >= 0x20000000u && w < 0x90000000u && !(w & 3) && nq < 64) q[nq++] = w;
            }
            flog("%s", line);
        }
    }
    return 1;
}
static const FMEParam p_dump[] = {{"formID", FME_PARAM_INT, 0}, {"bytes", FME_PARAM_INT, 0}};

static void load_plugins(void) {
    char dir[1300];
    snprintf(dir, sizeof dir, "%s/Data/FME/Plugins", rt_game_dir);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t l = strlen(de->d_name);
        if (l < 7 || strcmp(de->d_name + l - 6, ".dylib")) continue;
        char p[1600];
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        void *h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            flog("%s: %s", de->d_name, dlerror());
            continue;
        }
        int (*load)(const FMEInterface *) = (int (*)(const FMEInterface *))dlsym(h, "fme_plugin_load");
        const char **name = (const char **)dlsym(h, "fme_plugin_name");
        snprintf(cur_plugin, sizeof cur_plugin, "%s", name && *name ? *name : de->d_name);
        if (!load) {
            flog("%s: no fme_plugin_load", de->d_name);
            dlclose(h);
            continue;
        }
        int before = ncmds;
        if (!load(&api)) {
            flog("%s declined to load", cur_plugin);
            continue;
        }
        flog("loaded %s (%d commands)", cur_plugin, ncmds - before);
    }
    closedir(d);
    snprintf(cur_plugin, sizeof cur_plugin, "fme");
}

// after rt_init (the image is loaded), before the game runs
int fme_game_mapped;   // set once the game's memory exists (fme_init): before that, lookups must not touch it
void fme_init(void) {
    fme_game_mapped = 1;
    if (!ready) return;
    gvm_alloc(FME_TABLE, FME_RESERVE, 1, 0x04);   // commit it now: rt_init protects the whole window after the hook
    // the parser most of the game's commands use: the default for registered ones
    uint32_t cand[16] = {0}, cnt[16] = {0};
    for (uint32_t i = 0; i < FME_OLD_COUNT; i++) {
        uint32_t p = rds32(FME_OLD_TABLE + i * FME_ENTRY + E_PARSE);
        if (!p) continue;
        for (int k = 0; k < 16; k++)
            if (cand[k] == p || !cand[k]) {
                cand[k] = p;
                cnt[k]++;
                break;
            }
    }
    for (int k = 0; k < 16; k++)
        if (cnt[k] > cnt[0]) {
            cand[0] = cand[k];
            cnt[0] = cnt[k];
        }
    default_parse = cand[0];
    placeholder_exec = rt_host_fn(placeholder, "fme_unassigned");
    memcpy(gp(FME_TABLE), gp(FME_OLD_TABLE), FME_OLD_COUNT * FME_ENTRY);
    {
        uint32_t fme_vanilla_parser(
            uint16_t
                op);   // the game's commands with parameters: a parser that also takes "(expression)" arguments in source scripts
        for (uint32_t i = 0; i < FME_OLD_COUNT; i++) {
            uint32_t e = FME_TABLE + i * FME_ENTRY;
            if (rds16(e + E_NPARAMS) && rds32(e + E_PARSE) == default_parse)
                wrs32(e + E_PARSE, fme_vanilla_parser((uint16_t)(0x1000 + i)));
        }
    }
    {
        uint32_t mm_exec = rt_host_fn(menumode_exec_tramp, "fme_menumode_exec");
        uint32_t mm_cond = rt_host_fn(menumode_cond_tramp, "fme_menumode_cond");
        if (rds32(0x0118e318u + E_EXEC) == 0x005c4240u) {
            wrs32(0x0118e318u + E_EXEC, mm_exec);
            if (rds32(0x0118e318u + E_COND) == 0x0059c380u) wrs32(0x0118e318u + E_COND, mm_cond);
        }
        for (uint32_t i = 0; i < FME_OLD_COUNT; i++) {
            uint32_t e = FME_TABLE + i * FME_ENTRY;
            if (rds32(e + E_EXEC) == 0x005c4240u) wrs32(e + E_EXEC, mm_exec);
            if (rds32(e + E_COND) == 0x0059c380u) wrs32(e + E_COND, mm_cond);
        }
    }
    uint32_t empty = FME_TABLE + FME_COUNT * FME_ENTRY;   // "" in the reserved block
    wrs8(empty, 0);
    for (uint32_t i = FME_OLD_COUNT; i < FME_COUNT; i++) {
        uint32_t e = FME_TABLE + i * FME_ENTRY;
        memset(gp(e), 0, FME_ENTRY);
        wrs32(e + E_NAME, empty);
        wrs32(e + E_SHORT, empty);
        wrs32(e + E_DESC, empty);
        wrs32(e + E_OPCODE, 0x1000 + i);
        wrs32(e + E_EXEC, placeholder_exec);
        wrs32(e + E_PARSE, default_parse);
    }
    flog("command table at 0x%08x: %u game commands, room up to opcode 0x%x (default parser 0x%08x)", FME_TABLE,
         FME_OLD_COUNT, 0x1000 + FME_COUNT - 1, default_parse);
    set_opcode_base(FME_OWN_BASE);
    api.register_command(
        &(FMECommand){"GetFMEVersion", "", "the FME extension API's version", 0, 0, NULL, cmd_version, 0});
    api.register_command(&(FMECommand){"FMEPrint", "", "prints a string to the console", 0, 1, p_string, cmd_print, 0});
    api.register_command(
        &(FMECommand){"FMEDump", "", "logs a form's memory (formID, bytes)", 0, 2, p_dump, cmd_dump, 0});
    snprintf(cur_plugin, sizeof cur_plugin, "nvse");
    fme_nvse_init();
    snprintf(cur_plugin, sizeof cur_plugin, "fme");
    next_opcode = FME_DEV_BASE;
    load_plugins();
    flog("%d commands registered", ncmds);
}
