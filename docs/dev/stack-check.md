<!-- SPDX-License-Identifier: MIT -->

# Stack Check

Every `make` computes the worst-case stack depth of every FreeRTOS task in the build, gives each task the stack it
needs ([below](#each-builds-own-sizes)) and fails when a task's deepest call chain doesn't fit. `make BOARD=<b>
stack-check` prints the report again. Every image, from `tools/ci.sh`, a release or the build service, is checked
this way. It exists because an
overflow is invisible elsewhere: the host tests run the same code on large pthread stacks, and on the radio FreeRTOS'
overflow hook spins without a word. A 768-byte buffer in `codeplug_contact_find` once overflowed the start task at
boot; the check reported that chain 424 bytes over.

On the radio, the debug link's `tasks` view section shows what each task has really used: its least free stack since
it started ([debuglink.md](../spec/debuglink.md) 3.7, `CONFIG_TASK_STACKS`), and `tests/hil/test_task_stacks.py`
checks every task keeps 64 bytes. The check here is the worst case over every path; the view is what the code that ran
so far needed. A task low in the view but fine here points at a call the check doesn't see (a table line).

## How it works

| Input | From |
|---|---|
| Frames and direct calls | GCC's `-fcallgraph-info=su`, always on (`STACK_INFO` in the Makefile): a `.ci` file next to each object, or one for the LTO partition next to the `.elf`. It changes no code: the image is byte for byte the same without it |
| Tasks | Every `RTOS_TASK(fn, "name", STACK, ...)` (`core/app/rtos_static.h`) or `xTaskCreate` call in the compiled sources. `STACK`, the task's fixed size, is evaluated with the build's own preprocessor and flags, so `#if` choices count; the stack checked is the image's own, `<fn>_stack` ([below](#each-builds-own-sizes)). FreeRTOS' timer task is found the same way; its idle task is in the table |
| Calls through pointers | The sources, below, then the table |
| Code without a call graph | The disassembly of the `.elf` (`objdump`): the C library, the compiler's runtime, assembly. Every stack adjustment in a function is added up and direct calls are followed |

For each task the tool takes the deepest chain from the entry function:

```
free = stack - (deepest chain + port overhead + margin)
```

| Term | Value |
|---|---|
| Port overhead | What the RTOS port keeps on a task's stack besides the chain (`STACK_OVERHEAD` in `platform.mk`). STM32F4: 208 bytes, the exception frame with the FPU's lazy space and alignment (27 words) plus the context switch's r4-r11, lr and s16-s31 (25 words); interrupts then run on the main stack. HR_C7000: 68 bytes, the 17-word frame of an interrupt or a yield; handlers run on the interrupt stack and don't nest |
| Port overhead without the FPU | `STACK_OVERHEAD_NOFPU`, where the port saves the FPU's registers only for a task that has run a floating point instruction ([below](#the-fpu)). STM32F4: 72 bytes, the 8-word frame and alignment plus r4-r11 and lr. Unset: every task has `STACK_OVERHEAD` |
| Top of stack | 8 bytes, added to the port overhead on every platform: FreeRTOS starts a task below its stack's top word and aligns that down to 8 bytes, so the top 8 bytes are never used |
| Margin | `STACK_MARGIN`: 128 bytes by default, 64 where the platform has the [stack guard](#stack-guard) |

### The FPU

On a Cortex-M4F the FPU's context is part of a task's frame from its first floating point instruction on, at every
switch after it. So a task is charged `STACK_OVERHEAD` when anything it may call runs one, and `STACK_OVERHEAD_NOFPU`
otherwise. The tool looks at every function a task reaches, not only the deepest chain, in the disassembly: a
function's own instructions (`v...` on ARM) and the functions it calls directly there, through the table's `lib` cuts.
A task counts as using the FPU, too, when it reaches:

* a function the table names with `fpu` (code it calls by address, the codec),
* code outside the build (`@NAME`) that the table doesn't name with `nofpu`,
* an unresolved pointer call.

A function the ELF has no code for under its name or base name doesn't run (dead code, or only inlined into callers,
whose code is looked at). The ELF doesn't say which file a static function came from, so where two files have one of
the same name, the FPU counts if either copy runs it. The report prints the reason under each task charged the FPU (`FPU:`, with `-v` the task's
whole way to it).

### Each build's own sizes

The stack sizes at the creation sites are fixed, made for the maximal build. `make` links an image without the
stacks, `$(BUILD)/gen/sizing.elf`, writes each task's need into `$(BUILD)/gen/stack_sizes.h`, compiles
`core/app/task_stacks.c` with it and links the image, then checks that image against its own sizes:

```
stack words = (deepest chain + port overhead + margin), rounded up to 8 bytes, / 4
```

| Part | What |
|---|---|
| The header | `RTOS_STACK_SIZE(<entry>, n)` per task, `<entry>` its entry function. Rewritten only when a size changed. Only `core/app/task_stacks.c` includes it |
| A task's stack | Symbols, not an array in the creating file: `RTOS_TASK` (and `RTOS_STACK` for the idle and timer tasks, in `core/app/rtos_static.c`) refers to `<entry>_stack` and its size `<entry>_stack_words`, which `core/app/task_stacks.c`, outside LTO, defines from the header. A new size changes that one object and the link, never the code |
| The image without stacks | `$(BUILD)/gen/sizing.elf` leaves the stack symbols undefined (`--unresolved-symbols=ignore-all`): only its code is read. Each task's fixed size comes from its creation site, and the tasks to size are those whose stack symbols it lacks |
| The margin | At least 64 bytes: on the radio every task keeps that much free (`tests/hil/test_task_stacks.py`) |
| A chain that may be short | A task that reaches an unresolved pointer call, a guessed frame (a function in the image with neither call graph nor disassembly), a frame that grows at run time (`alloca`, a variable length array) or recursion the table doesn't bound gets at least its fixed size: `*` and the reason in the `stack sizes` lines. If that size doesn't evaluate, the build fails |
| The image | The same LTO input as the image without stacks, so the same code, with the stacks placed: its check is the check of the sizes. A task over its stack there fails the build |
| Nothing changed | `$(BUILD)/gen/stack_model.stamp`, `stack_sizes.stamp` and `stack_check.stamp` skip the model, the sizing and the check while their inputs (the objects, or the image), `tools/stack_check.py` and the table are unchanged. `make stack-check` checks again anyway |
| Build time | The check's model of the sources needs only the objects, so `$(BUILD)/gen/stack_model.cache` is made while the image without stacks links, the work for each file spread over the CPUs. The second link compiles only `core/app/task_stacks.c`, which is outside LTO (`LTO_EXCLUDE`). With GCC 15 the image without stacks leaves LTO's code in `$(BUILD)/lto-cache` (`-flto-incremental`; that link empties it first), and the image, its LTO input the same, takes the code from there. What the tool works out from the sources is kept in `$(BUILD)/gen/stack_check.cache`, keyed on everything it reads (the sources' content, the call graph, the disassembly without addresses, the tool and its arguments), so the check of the image reuses it; the model stays in its own file, read again only if a run needs it. The list of sources and their content key are kept beside the model and reused while every object, dependency file and source has the size and time it had. `objdump` runs while the tool reads the rest |
| A task the link dropped | A task whose entry isn't in the image (the code that creates it is unused in this build) is left out of the sizes and the check |
| A task created another way | Without `RTOS_TASK` or `RTOS_STACK`, a task keeps the fixed size at its creation site, listed under the `stack sizes` line and left out of its totals |

Each configuration is sized and checked as it is built, so a switch off or a build option that reaches other code (a
floating point path under an `#else`, say) gets the stacks that code needs. A fixed size counts only for a task whose
chain may be short.

A task over its stack prints `OVER` and its whole chain with each frame.

### Pointer calls

A call through a function pointer has no target in GCC's graph. The tool reads the call site's source and works out
what the pointer can hold:

| Call | Targets |
|---|---|
| Through a struct field, `board.radio->tx(...)`, `s->cb(...)`, `tab[s[i].n]->op()` | The struct's type is followed from the variable's declaration (a parameter, a local, a file-scope or `extern` variable) through the members. Every function stored into that field of that type: designated or positional initializers, assignments, compound literals |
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
| `recursion FUNCTION...` | Not recursion: a function that calls the interface it implements, never itself (not reported). Recursion that runs again goes in `recursion-charged` |
| `recursion-charged FUNCTION...` | Recursion reviewed: the cycle runs at most once more. Its deepest way round, each frame once, is added at the function, so it counts on the chains through it only (`recursion:` under a task whose deepest chain has it); the build fails if more than 12 functions lie on its cycles |
| `fpu FUNCTION...` | Runs floating point instructions the disassembly doesn't show (code it calls by address) |
| `nofpu @NAME...` | Code outside the build that runs none, or never returns to the task |

An `fpu` name that no `lib` or `extern` line, function of the build or source has fails the check (a name misspelled
or renamed would drop a task's FPU charge); a `nofpu` name must be an `extern` line's.

The AMBE+2 codec runs on the audio task's stack: 4046 bytes measured on an STM32F4 radio (`codec-<id>.md`), so
`stm32_codec_call` counts 4104 with the veneer. The HR_C7000 builds call the same library by address with 4096 bytes
assumed (not measured on C-SKY).

One C library path needs arguments RadioFoundry never passes and is cut with a `lib` line: the floating point conversions of
`printf`. Check the comment in the table before adding a call that breaks the assumption (`%f`).

## Reading the report

```
stack check <b>: port overhead 216 bytes with the FPU, 80 without, margin 128 bytes, 10 tasks (bytes)
  start    ok   stack  2880  deepest  2520  port  80  free   152  (startup_task, core/app/app.c:172)
      startup_task > satellite_channels_sync_job > satellite_channels_sync > zone_edit_new > create_locked > write...
  radio    ok   stack  3104  deepest  2308  port 216  free   452  (radio_task, core/radio/radio_task.c:455)
      FPU: radio_task > dmr_follow.constprop.0 > copy_call.constprop.0
      radio_task > radio_sm_request > scan_start > scan_step > scan_stop > dual_tune > enter_vfo > tune > m_start > ...
  ...
  prvIdleTask ok   stack   576  deepest   224  port  80  free   144  (prvIdleTask, table)
      prvIdleTask > prvCheckTasksWaitingTermination > vPortFree > xTaskResumeAll > xTaskIncrementTick > crash_assert...
  21 functions without a call graph counted as 64 bytes each (-v lists them)
stack check <b>: every task fits, the least free: prvIdleTask 144 bytes
```

| Option | Shows |
|---|---|
| `make ... stack-check STACK_CHECK_ARGS=-v` | Every task's chain with frames and files, the calls resolved by the field name alone (type unknown at the call site), the pointers never set, the library functions taken from the disassembly |
| `STACK_MARGIN=256` | A different margin |
| `STACK_CHECK_REPORT_ONLY=1` | Reports without failing (a board's `config.mk` may set it while its graph is incomplete; none does) |

## Stack guard

On the Cortex-M platforms whose part has an MPU, the MPU makes 32 bytes of the margin read-only, so a stack that runs past what the check
counted faults at its first push there instead of writing over the RAM below. The crash log keeps the fault
([crash-log.md](../spec/crash-log.md)).

| Part | What |
|---|---|
| Where | The first 32-byte block at or above a stack's lowest address: within its lowest 56 bytes, inside the margin (64 bytes on these platforms; a platform whose part has no MPU keeps 128). No RAM of its own |
| Task stacks | One MPU region, moved to the running task's stack at each switch (`traceTASK_SWITCHED_IN`) |
| Main stack | One region at its lowest address (`_end`), set before the scheduler starts |
| Reads | Allowed: FreeRTOS' overflow check and the free-stack readouts read the bottom of a stack |
| Code | `platform/cortexm/stack_guard.h`. A part without an MPU runs without the guards; the crash view's `crash.guard` says which |
| Check | `rfoundry_debug.py crash test stack` writes into the host link task's guard: a fault record where `crash.guard=1`, an assertion where it is 0 |

The guard catches a stack that grows into it. A frame of more than the margin, reserved in one step, can skip it.
HR_C7000 has no guard.

## Limits

* Recursion is counted once. The table's `recursion` lines name the cycles reviewed (a guard that stops a second
  entry, a wrapper that only seems to call itself); a `recursion-charged` line counts one more trip as well. The
  report lists the others, `-v` with each cycle's way round.
  RadioFoundry has no deep recursion.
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
* The sources are read as written, without the preprocessor: a file the build compiles out under a whole-file `#if`
  still counts its stores. A store into a field of a type the tool can't find counts for that field name in every
  struct, and only the headers a source's dependency file lists are read. So such a file includes its own header
  before the guard (the header guards its own contents), as `core/m17/m17Voice.c` does: on one board its counter
  stores into `lost` once made `dmr_call`'s `sink->lost` reach the hotspot's `up_lost`, 72 bytes too deep for the
  start task.
* The disassembly walk adds every stack adjustment of a function, so a library function with several exit paths
  counts more than it uses. It doesn't see calls through registers in library code, neither for the depth nor for the
  FPU.
* A function the call graph and the image both lack is counted at 64 bytes (`--lib-default`): a pointer store the
  sources show in code the build leaves out (an `#if` the scan doesn't evaluate). It can't run. One the image has but
  neither the graph nor the disassembly measures is a guess.
