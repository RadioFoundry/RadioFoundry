/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 The RadioFoundry Authors */
/* Code that must run from the flash's zero-wait part on parts that have one (GD32F30x, AT32F43x), INCLUDEd at the
 * start of .text by their common.ld, which checks that __text_hot_end stays inside that part. __attribute__((hot))
 * code, then the kernel's scheduling, queue and list code (every task switch, lock and wait) the C library's
 * copies and the 64-bit division calls (core/support/div64.c; the sample paths) */
*(.text.hot .text.hot.*)
*(.text.PendSV_Handler .text.SVC_Handler)
*(.text.vPort* .text.xPort* .text.pxPort* .text.xQueue* .text.prvCopy* .text.prvIsQueue* .text.prvUnlockQueue)
*(.text.xTask* .text.vTask* .text.uxTask* .text.ulTask* .text.prvAddCurrentTaskToDelayedList .text.prvIdleTask)
*(.text.prvCheckTasksWaitingTermination .text.prvResetNextTaskUnblockTime .text.vList* .text.uxList*)
*(.text.memcpy .text.memset .text.__udivmoddi4 .text.udiv_digit .text.__aeabi_uldivmod .text.__aeabi_ldivmod)
*libgcc.a:_aeabi_uldivmod.o(.text .text.*)
*libgcc.a:_aeabi_ldivmod.o(.text .text.*)
__text_hot_end = .;
