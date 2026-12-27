<!-- SPDX-License-Identifier: MIT -->

# Gotchas 13: Build and toolchain

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**13.1 csky GCC 14 on CK801 runs away.** Build newlib for ck803s only. Toolchain built from source (binutils, GCC 14,
newlib) on Linux arm64, about 45 minutes.

**13.3 Case-insensitive file systems.** Make's built-in .S to .s rule deleted an assembly source on APFS. Disable
built-in suffix rules.

**13.4 Reproducible images.** Pinning the version string and build date made byte-for-byte comparisons of refactors
possible (build_all --compare). Keep that ability. A date or time in the image comes from the commit's time
(`RFOUNDRY_GIT_TIME` and the strings the Makefile makes from it), never `__DATE__` or `__TIME__`: those made two builds
of one commit differ in size, not just in the date. The firmware builds with `-Werror=date-time`.

**13.5 One hardware version needed main.c unoptimized** in one configuration; one image per board version;
the wrong build is harmless but deaf.

**13.7 A GPS power pin that is a flash chip select elsewhere.** On non-GPS units the GPS power pin may be a flash chip select: drive it only after
NMEA has been heard (listen 5 s at power on). A UART framing or noise error stops DMA reception for good unless the
error path restarts it; accept any NMEA talker and an 82-character line plus CR LF.

**13.8 Canceled menu edits must re-apply hardware state** (GPS and USB modes) after restoring the old values.

**13.10 Link order changes LTO code.** `$(wildcard)` returns files in an order that depends on the make: GNU make 4.3
(CI) sorts it, macOS's make 3.81 doesn't. With LTO the object order on the link line steers inlining and
code order, so the same commit and the same Arm GNU Toolchain release gave different code on the two: `make stack-check`
disagreed by 8 to 16 bytes on a task (CI's ui task over its stack while the Mac's passed). Rule: sort every
`$(wildcard)` that feeds the build (sources, generated tables); `tools/stack_check.py` reads its `.ci` files in name
order for the same reason. The figures then match CI byte for byte.

**13.11 An STM32F4 clone with 3 priority bits.** The Geehy APM32F405/407 implements 3 NVIC priority bits, not the
STM32F4's 4, and keeps only the top 3 of each priority byte. FreeRTOS checks at scheduler start that
`configMAX_SYSCALL_INTERRUPT_PRIORITY` has no bit the hardware lacks; at 5 (0x50) it had, so the check failed every
boot, before the display or USB came up: a black screen that only the update mode survives. Rule: keep
`configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY` even (`platform/stm32f4/main.c` asserts it at build time), and don't
let correctness depend on two interrupts one apart (4 and 5, 6 and 7) preempting each other: on the clone they are
one level. STM32F4 boards; built, not run on a clone.

**13.12 No double in firmware code, and no 64-bit division in hot code.** No core has a double-precision FPU; the
Cortex-M4F's is single precision, the C-SKY core has none. A `double` constant, `sqrt()` or `cos()` pulls in soft-float
calls and libm (several KB) and is slow; LTO only drops it when every caller is dead. A 64-bit division is a call too
(`core/support/div64.c`, small in place of the compiler library's): about 100 instructions for a divisor under 2^32,
several times that for a larger one. That is fine once a call, a retune, a packet or a burst, but not in a clock read
(`platform/cortexm/time_fold.h`) or a loop over samples or symbols, which use 32-bit math or carry the remainder. Shift
a power of two out of a larger divisor. Rule: integer fixed point (1e-7 degree, x10 units, carried remainders);
float only where a single-precision FPU does it in hardware. `tools/ci.sh` warns when a default or maximal image links
double or libm code.

**13.13 The C-SKY HI/LO unit is not saved on a context switch.** On `ck803s` without `-mdsp`, every 32 x 32 -> 64
product is a `__muldi3` call at any `-O`. With `-mdsp`, GCC 14 makes them inline in the core's HI/LO multiply unit
(`muls`, `mulu`, `mulsa` and friends, read back with `mfhi` and `mflo`), 64 x 64 products too. The `hrc7000` port's
context switch and interrupt entry save r0-r13, r15, PSR and PC, not HI and LO (`platform/hrc7000/freertos/portasm.S`),
so two users of the unit corrupt each other's products silently. Rule: `-mdsp` goes only on objects whose code runs
in one task, with no interrupt handler among their callers: today the c2fx objects (`M17_CODEC_PLATFORM_FLAGS` in
`platform/hrc7000/platform.mk`), which run in the audio task alone, as does the stock AMBE codec, which uses the unit
too but is not part of the image. Never as a platform-wide flag. After every link `tools/csky_hilo_check.py` (the
platform's `ELF_CHECK`) fails the build if any other input section holds a HI/LO instruction. Trap for anyone reading
the image: the linker keeps the first object's `Tag_CSKY_ISA_FLAGS` (no DSP), so `objdump -d` of the ELF prints every
HI/LO instruction as `.long`. Disassemble a copy with the DSP bits set in that attribute, as the check does, or the
objects themselves.
