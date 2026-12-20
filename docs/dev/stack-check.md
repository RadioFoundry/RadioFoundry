<!-- SPDX-License-Identifier: MIT -->

# Stack Check

`make BOARD=<b> stack-check` computes the worst-case stack depth of every FreeRTOS task in a build and fails when a
task's deepest call chain doesn't fit its stack. `tools/ci.sh` runs it on each board's default and maximal
configuration, `--quick` too, so every pull request's firmware jobs check both. It exists because an overflow is
invisible elsewhere: the host tests run the same code on large pthread stacks, and on the radio FreeRTOS' overflow
hook spins without a word. A 768-byte buffer in `codeplug_contact_find` once overflowed the start task at boot; the
check reported that chain 424 bytes over.

On the radio, the debug link's `tasks` view section shows what each task has really used: its least free stack since
it started ([debuglink.md](../spec/debuglink.md) 3.7, `CONFIG_TASK_STACKS`), and `tests/hil/test_task_stacks.py`
checks every task keeps 64 bytes. The check here is the worst case over every path; the view is what the code that ran
so far needed. A task low in the view but fine here points at a call the check doesn't see (a table line).

## How it works

| Input | From |
|---|---|
| Frames and direct calls | GCC's `-fcallgraph-info=su`, always on (`STACK_INFO` in the Makefile): a `.ci` file next to each object, or one per LTO partition next to the `.elf`. It changes no code: the image is byte for byte the same without it |
| Tasks | Every `RTOS_TASK(fn, "name", STACK, ...)` (`core/app/rtos_static.h`) or `xTaskCreate` call in the compiled sources. `STACK` is evaluated with the build's own preprocessor and flags, so `#if` choices count. FreeRTOS' timer task is found the same way; its idle task is in the table |
| Calls through pointers | The sources, below, then the table |
| Code without a call graph | The disassembly of the `.elf` (`objdump`): the C library, the compiler's runtime, assembly. Every stack adjustment in a function is added up and direct calls are followed |

For each task the tool takes the deepest chain from the entry function:

```
free = stack - (deepest chain + port overhead + margin)
```

| Term | Value |
|---|---|
| Port overhead | What the RTOS port keeps on a task's stack besides the chain (`STACK_OVERHEAD` in `platform.mk`). STM32F4: 208 bytes, the exception frame with the FPU's lazy space and alignment (27 words) plus the context switch's r4-r11, lr and s16-s31 (25 words); interrupts then run on the main stack. HR_C7000: 68 bytes, the 17-word frame of an interrupt or a yield; handlers run on the interrupt stack and don't nest |
| Margin | `STACK_MARGIN`, 128 bytes by default |

A task over its stack prints `OVER` and its whole chain with each frame.

### Pointer calls

A call through a function pointer has no target in GCC's graph. The tool reads the call site's source and works out
what the pointer can hold:

| Call | Targets |
|---|---|
| Through a struct field, `board.radio->tx(...)`, `s->cb(...)` | The struct's type is followed from the variable's declaration (a parameter, a local, a file-scope or `extern` variable) through the members. Every function stored into that field of that type: designated or positional initializers, assignments, compound literals |
| Through a variable or parameter | What is assigned to the variable; for a parameter, what callers pass in that position. A call through a struct field passes to the functions stored in that field, and two files' static functions of one name keep their own parameters. Stores of one pointer into another are followed. A conditional `c ? a : b` stores `a` and `b`, not what `c` tests; a comparison or `&&`, `||`, `!` stores a number, no pointer. A store into a member of a number type (`uint8_t`, `bool`, ...) is not followed. A type named by a macro (`#define mcu_gps_cfg_t at32_gps_cfg_t`) is that type |
| Inside a macro, `LOCK()` | The macro is expanded first |
| In an argument, `f(x, p->g())` | GCC files it at the outer call's position; the tool looks inside the arguments |

A pointer the sources store into but that never holds a function of this build is not called: an optional
`board_t` operation the radio leaves NULL, a callback whose setter nothing in the build calls. `-v` lists these.
A pointer with no store in sight is reported as unresolved. Unresolved calls don't fail the check, but each one could
hide a deeper chain: add it to the table.

### The table

`tools/stack_check_edges.txt` holds what the sources and the graph can't show, for every board in one file:

| Line | Meaning |
|---|---|
| `task FUNCTION STACK` | A task the scan can't find (FreeRTOS' idle task: its entry is a variable) |
| `ptr NAME TARGET...` | Calls through a field, variable or parameter called NAME |
| `call FUNCTION TARGET...` | Every pointer call FUNCTION makes |
| `file PATH TARGET...` | Pointer calls in PATH the sources don't resolve |
| `lib FUNCTION BYTES` | A fixed stack for a function without call graph; also cuts the disassembly walk there |
| `extern NAME BYTES` | Code outside the build, a target written `@NAME` (the codec) |
| `recursion FUNCTION...` | Recursion known to be bounded |

The AMBE+2 codec runs on the audio task's stack: 4046 bytes measured on an STM32F4 radio (`codec-<id>.md`), so
`stm32_codec_call` counts 4104 with the veneer. The HR_C7000 builds call the same library by address with 4096 bytes
assumed (not measured on C-SKY).

One C library path needs arguments RadioFoundry never passes and is cut with a `lib` line: the floating point conversions of
`printf`. Check the comment in the table before adding a call that breaks the assumption (`%f`).

## Reading the report

```
stack check <b>: port overhead 68 bytes, margin 128 bytes, 10 tasks (bytes)
  start    ok   stack  2560  deepest  1892  free   472  (startup_task, core/app/app.c:118)
      startup_task > radio_core_start > radio_sm_init > aprs_init > reload_cfg > load_identity > codeplug_aprs > flas...
  ...
  prvIdleTask ok   stack   512  deepest   140  free   176  (prvIdleTask, table)
      prvIdleTask > prvCheckTasksWaitingTermination > vPortFree > xTaskResumeAll > xTaskIncrementTick > vApplicationT...
  recursion (each cycle counted once): materialize, n_macs, n_receive, n_select, n_selected, n_send, n_tick, n_up, room
  21 functions without a call graph counted as 64 bytes each (-v lists them)
stack check <b>: every task fits, the least free: prvIdleTask 176 bytes
```

| Option | Shows |
|---|---|
| `make ... stack-check STACK_CHECK_ARGS=-v` | Every task's chain with frames and files, the calls resolved by the field name alone (type unknown at the call site), the pointers never set, the library functions taken from the disassembly |
| `STACK_MARGIN=256` | A different margin |
| `STACK_CHECK_REPORT_ONLY=1` | Reports without failing (a board's `config.mk` may set it while its graph is incomplete; none does) |

## Stack guard

On the Cortex-M platforms the MPU makes 32 bytes of the margin read-only, so a stack that runs past what the check
counted faults at its first push there instead of writing over the RAM below. The crash log keeps the fault
([crash-log.md](../spec/crash-log.md)).

| Part | What |
|---|---|
| Where | The first 32-byte block at or above a stack's lowest address: within its lowest 56 bytes, inside the margin. No RAM of its own |
| Task stacks | One MPU region, moved to the running task's stack at each switch (`traceTASK_SWITCHED_IN`) |
| Main stack | One region at its lowest address (`_end`), set before the scheduler starts |
| Reads | Allowed: FreeRTOS' overflow check and the free-stack readouts read the bottom of a stack |
| Code | `platform/cortexm/stack_guard.h`. A part without an MPU runs without the guards |
| Check | `rfoundry_debug.py crash test stack` writes into the host link task's guard: a fault record where the platform has the guard, an assertion where it has none |

The guard catches a stack that grows into it. A frame of more than the margin, reserved in one step, can skip it.
HR_C7000 has no guard.

## Limits

* Recursion is counted once and listed. RadioFoundry has no deep recursion; the cycles found are mutual calls through callbacks
  (the network stack's `n_*`, the audio mixer).
* Interrupt handlers on the main stack (STM32) aren't checked: they nest, and the stack has no size of its own (it may
  grow down to the end of `.bss`). Its canary and `tasks.irq_free` watch it on the radio instead. Where they have a stack of their own and run one at a
  time (HR_C7000), the platform's `STACK_IRQ` names that stack (its size, or the two linker symbols at its ends so the
  size is the one linked) and the function that installs a handler: every function passed to it is a root, and the
  deepest plus the margin must fit (the `irq` line). A handler installed any other way is missed. The interrupt stack's canary and `tasks.irq_free` catch what the check misses on the radio.
* The code before the scheduler starts (`main`) runs on the main stack. Where that stack has a size of its own the
  platform names its ends (`--startup-stack-symbols`) and `main` is checked against it like a task (the `start-up`
  line): on HR_C7000 it is the top 2 KB of the RTOS heap, which hands nothing out before the scheduler runs
  (`platform/hrc7000/common.ld`). Elsewhere it isn't checked.
* A pointer call whose target is computed at run time (an address from a table the sources don't spell) needs a table
  line.
* The disassembly walk adds every stack adjustment of a function, so a library function with several exit paths
  counts more than it uses. It doesn't see calls through registers in library code.
