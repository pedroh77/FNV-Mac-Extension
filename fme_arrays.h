// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Braden Bowdish
// FME's array variables (fme_nvse_arrays.c), shared with the expression engine.
#pragma once
#include <stdint.h>
enum { V_NONE, V_NUM, V_FORM, V_STR, V_ARR };
enum { ARR_ARRAY = 1, ARR_MAP = 2, ARR_STRINGMAP = 3 };
typedef struct {
    int type;
    union {
        double n;
        uint32_t form;
        char *s;
        uint32_t arr;
    };
} Val;
typedef struct {
    Val key, v;
} ArrEl;
typedef struct {
    int kind;
    uint8_t mod;
    int refs;
    ArrEl *el;
    uint32_t n, cap;
} Arr;
Arr *fme_arr(uint32_t id);
uint32_t fme_arr_new(int kind, uint8_t mod);
void fme_arr_destroy(uint32_t id);
void fme_arr_retain(uint32_t id);
void fme_arr_release(uint32_t id);
Val *fme_arr_get(uint32_t id, const Val *key);
int fme_arr_set(uint32_t id, const Val *key, const Val *v);
int fme_arr_erase(uint32_t id, const Val *key);
void fme_arr_push(uint32_t id, const Val *v);
int fme_arr_find(const Arr *a, const Val *key, int *at);
void fme_val_free(Val *v);
void fme_arr_dump(uint32_t id, int depth);
