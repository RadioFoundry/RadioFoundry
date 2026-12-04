<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Static RAM

Static RAM is every byte the linker places in a writable memory region: `.data`, `.bss`, the reserved main and
interrupt stacks, the RTOS heap array, code that runs from RAM and memory kept across a reset. One section is left out:
a heap the linker script stretches over the rest of a region (`.ccmheap`), which would hide growth of the others.
Task stacks and kernel objects are statics (`core/app/rtos_static.h`), so they count like any variable, and a build
whose stacks don't fit fails to link. A heap array in `.bss` counts with its full size; a stretched heap is not
counted at all. The RTOS heap holds only the buffers `core/app/rtos_heap.h` lists ([Stack check](stack-check.md)
covers each stack).

## Report

```
make BOARD=<b> ram-report                            # an LTO=0 build in build/t-ram, then the report
make BOARD=<b> ram-report RAM_REPORT_ARGS=--all      # every symbol, not the 40 largest
tools/ram_report.py build/<dir>/rfoundry_<b>.map     # any map
tools/ram_report.py --diff before.map after.map      # what changed, largest first
```

The report lists the bytes by section, directory, object and symbol, from the map file alone. Each list adds up to the
total.

| Row | Meaning |
|---|---|
| `t.22` | A function's static local `t`; the diff drops the number, which moves between builds |
| `dmr_isr` in a RAM code section | A function that runs from RAM, by its name |
| `(.ccmbss)` and other names in parentheses | A section the source names itself: its contents aren't listed one by one |
| `(linker script)` | A reservation with no object behind it, such as the main or interrupt stack |
| `(alignment fill)` | Padding between variables. The linker scripts sort `.data` and `.bss` by alignment, so little is left |
| `ltrans3.ltrans.o` under `(LTO partitions)` | A link time optimization partition: code from many sources |

Objects and symbols need an `LTO=0` build: with link time optimization the map names partitions, not sources, and a
partition's contents change from build to build, so a diff of two such maps says little. The totals of an `LTO=0`
build differ a little from the default build's. An `LTO=0` image can be too big for its flash; `make ram-report` then
says so and reports from the map, which still places every RAM section.

To measure a change, keep the map from before it:

```
make BOARD=<b> ram-report && cp build/t-ram/rfoundry_<b>.map before.map
# change the code
make BOARD=<b> ram-report && tools/ram_report.py --diff before.map build/t-ram/rfoundry_<b>.map
```

Remove `build/t-ram` afterwards.

## Ratchet

Each board records the most static RAM its default build may use: `ram_static` in `[ci]` of `boards/<b>/board.toml`
([The board registry](board-registry.md)). The figure is for the default built with its own task stacks
(`make BOARD=<b> STACK_SIZES=1`, [Each build's own sizes](stack-check.md#each-builds-own-sizes)), as release and build
service images are, rounded up to a 512 B step, so a change of a few bytes needs no new figure. `tools/ci.sh`'s firmware step checks every default build that way, `--quick` too (not `--matrix`,
which builds no default); after an earlier failure on the board it has no such build and skips the check:

| Build's static RAM | Result |
|---|---|
| Over the figure | Fails |
| At the figure, or less than a step under | Passes |
| A whole step or more under | Warns: lower the figure to the one it prints, to keep the saving |
| No figure | Fails, printing the figure to record |

A change that needs more RAM raises the figure in the same commit, where the reviewer sees it. Say why in the commit
message. The figures come from the toolchain CI pins (`platform.toml` `[toolchain]` `version`); another compiler can
differ by a few bytes. With a compiler of another major.minor version, or without the board registry, the check is
skipped and prints the build's figure.

```
make BOARD=<b> STACK_SIZES=1
tools/ram_report.py --check <bytes> build/<b>/rfoundry_<b>.map
```
