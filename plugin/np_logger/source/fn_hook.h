// FounderNet safe function hooking (see fn_hook.c). License: GPL-3.0.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
    void *stub;          // call this to run the original function
    uint64_t target;
    uint8_t saved[32];
    size_t savedLen;
    int installed;
} FnHook;

int  fn_hook_install(FnHook *h, uint64_t target, void *hookFn, char *why, size_t whyLen);
void fn_hook_remove(FnHook *h);
