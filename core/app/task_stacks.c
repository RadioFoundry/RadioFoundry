// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Each task's stack at the size the stack check gave it for this build (docs/dev/stack-check.md), and that size in
// words as the value of a symbol: entry_stack and entry_stack_words, which RTOS_STACK names (rtos_static.h). The
// generated stack_sizes.h holds one RTOS_STACK_SIZE(entry, words) a task. Built without LTO (LTO_EXCLUDE): a new size
// changes only this object, and the link reuses the rest of the code as LTO made it
#include "app/rtos_static.h"

#define RTOS_STACK_SIZE(fn, words)										\
	extern StackType_t fn##_stack[(words)];									\
	StackType_t fn##_stack[(words)] RFOUNDRY_RTOS_RAM __attribute__((aligned(8)));				\
	__asm__(".globl " #fn "_stack_words\n\t.set " #fn "_stack_words, " #words);

#if __has_include("stack_sizes.h")
#include "stack_sizes.h"
#endif
