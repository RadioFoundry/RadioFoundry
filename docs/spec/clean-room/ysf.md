# Yaesu System Fusion (YSF / C4FM) Clean-Room Protocol Specification

| Item | Value |
|---|---|
| Status | Clean-room protocol specification; feasibility stage. No conformant YSF engine is claimed yet. |
| Scope | Air interface facts needed to recognise, receive, and later decode Yaesu System Fusion C4FM traffic on the RT-4D. Receive only. |
| Target hardware | RadioFoundry RT-4D: Artery AT32F423CCT7 (Cortex-M4F, 144 MHz, 256 KB flash, 48 KB SRAM) plus the HF6853/BK7252 DMR baseband and its patched calibration RX symbol stream. |
| Radio policy | The bench RT-4D is receive-only. No RF transmission is performed from it, and YSF TX is outside this specification. |
| Key | `[YDS]` = Yaesu primary reference below; `[RF-*]` = RadioFoundry in-tree RT-4D documents/code. |

## 1. Provenance

| Source | Version / date | Location | Terms | Facts taken from it |
|---|---|---|---|---|
| Yaesu Musen Co., Ltd., *Amateur Radio Digital Standards* `[YDS]` | Version 1.0, 2013-01-15; Revision 1.02, 2015-07-29 | Primary URL: <https://yaesu.com/Files/DFDF4D53-1B78-7375-E6C7A6E4B192BE13/Yaesu_Amateur%20Radio%20Digital%20Specs_1V02_EN-GB.pdf> (retrieved via public mirror <https://qsl.net/kb9mwr/projects/dv/yaesu/Yaesu_Amateur%20Radio%20Digital%20Specs_1V02_EN-GB.pdf>) | Copyright Yaesu Musen Co., Ltd. The PDF states no open-source or redistribution licence. Treated as a reference-only normative document; no text or tables are redistributed. | C4FM symbol/deviation mapping (Table 3-1), symbol rate and RRC filter (3.2), frame timing and 960-bit frame (3.1, 4.1), frame layouts (4.2–4.4), FS value (4.2.1(3)), FICH content and coding (Table 4-1, 4.5(1)), DCH/VCH allocations and coding (4.2.1(7), 4.5(2)–(3), 4.4(7)), codec names and rates, start/keep/stop and synchronization rules (4.6–4.7). |
| RadioFoundry RT-4D in-tree documentation and MIT code `[RF-VFO]`, `[RF-PATCH]`, `[RF-FEAS]`, `[RF-MOCK]` | Repository state at authoring time, 2026-12-16 | `docs/spec/rt4d-vfo-auto.md`, `docs/spec/rt4d-hf6853-patch.md`, `docs/spec/rt4d-multimode-feasibility.md`, `docs/spec/rt4d-hf6853-mock.md`, `boards/rt4d/vfo_detect.c`, `boards/rt4d/vfo_auto.*`, `boards/rt4d/mock/` | MIT (project code/specs); vendor firmware is not included | RT-4D hardware limits, HF6853 calibration symbol stream format, resident detector implementation, `0x52`/`0x53`/`0x54` mock contract, optional mode-pack policy. Not an independent air-interface authority. |

No independent secondary protocol description was used as a normative source. The product labels `DN` and `VW` are Yaesu naming for the modes specified in `[YDS]` §4.2 and §4.4; no permissive licence is asserted for `[YDS]` or any Yaesu material.

**Excluded sources.** The separate GPL-3.0-or-later DM-32/NXDN/P25 "Lyra" tree and third-party implementations (including MMDVM/MMDVMHost, DSDcc, OP25, GopherTrunk, and other open-source digital-voice stacks) were **not** opened, read, grepped, or copied for this document. Project-wide provenance and the earlier Lyra-contact disclosure are recorded in [README.md](README.md).

## 2. Clean-Room Declaration and Implementation Rules

1. This document was written from the primary Yaesu document and RadioFoundry's own MIT RT-4D materials only. All prose and tables are original; numeric protocol facts are cited to the source sections above.
2. Implementations must be written from this written specification and verified against its vectors and bench captures. Do not copy code, identifiers, comments, lookup tables, or bit-exact table layouts from GPL firmware or from any third-party implementation.
3. No vendor or DVSI AMBE+2 binaries, object code, source, or codebook tables may enter the MIT tree. Voice handling must use an independently licensed module with its own notice, or the HF6853 module's own vocoder once the tap in §6 is bench-validated.
4. The HF6853 vocoder tap (`0x52`/`0x53`/`0x54`) is host/mock-tested only. It must not be described as working YSF voice until validated on real HF6853 hardware.
5. If the module tap fails validation, an alternate licensed or open codec path requires a separate licence and patent review before integration. Do not assume that an open implementation's licence covers DVSI patent or table rights.
6. The RT-4D bench radio remains receive-only. No YSF transmit path, transmit deviation calibration, or PA keying is in scope.
7. Protocol facts not confirmed in `[YDS]` must be marked provisional in code comments and tied to a bench gate in §7.

## 3. Physical Layer: C4FM

Yaesu System Fusion uses Continuous 4-level Frequency Modulation (C4FM), a 4-level FSK scheme with pulse shaping and four mapped two-bit symbols `[YDS §3.1–3.2]`.

| Property | Value | Source / note |
|---|---|---|
| Modulation | C4FM, 4-level FSK | `[YDS §3.1(2), §3.2(1)]` |
| Symbol rate | 4800 symbols/s | `[YDS §3.2(3)]`, `T = 1/4800 s` |
| Gross bit rate | 9600 bit/s (2 bits per symbol) | `[YDS §3.1(7)]` |
| Channel spacing | 12.5 kHz operational convention | `[YDS §3.1(6)]` defers channel spacing to amateur-band rules; 12.5 kHz is the system convention |
| Frame length | 100 ms = 960 bits = 480 symbols, 10 frames/s | `[YDS §3.1(8), §4.1(1)]` |
| Baseband filter | Root-raised-cosine, roll-off `α = 0.2`, symbol spacing `T = 1/4800 s`; same limit applies to transmit and frequency-detector receive baseband | `[YDS §3.2(3)–(4)]` |
| Frequency tolerance | ±5 ppm | `[YDS §3.3(7)]` |
| Maximum deviation | Less than ±4950 Hz | `[YDS §3.3(8)]` |
| Modulation accuracy | 10% or less | `[YDS §3.3(9)]` |

The input bit stream is split into dibits starting at the leading bit and then mapped to symbols. The mapping in `[YDS Table 3-1]` is Gray-coded:

| Dibit | Symbol | Wide deviation | Narrow deviation |
|---|---|---|---|
| `00` | +1 | +900 Hz | +450 Hz |
| `01` | +3 | +2700 Hz | +1350 Hz |
| `10` | -1 | -900 Hz | -450 Hz |
| `11` | -3 | -2700 Hz | -1350 Hz |

Notes for implementers:

- The FICH `Dev` bit selects wide (`0`) or narrow (`1`) deviation for the transmission `[YDS Table 4-1]`. The mapping table itself is fixed; receivers must tolerate both level sets, and the HF6853 slicer thresholds for each set require bench calibration on RT-4D (§7).
- Bit order is MSB-first within the serial stream; multi-bit fields and the 40-bit FS are read from their leading (leftmost/highest) bit.
- The 40-bit FS `0xD471C9634D` is therefore the dibit sequence `11 01 01 00 01 11 00 01 11 00 10 01 01 10 00 11 01 00 11 01`, or symbols `-3,+3,+3,+1,+3,-3,+1,+3,-3,+1,-1,+3,+3,-1,+1,-3,+3,+1,-3,+3`. This is a useful host and bench vector.
- A ±1-level error is one symbol error but one bit error (LSB flip); a ±3 crossover can change both bits. Error budgets must state whether they count bits or symbols.

## 4. Frame Structure

Every 100 ms frame comprises a 40-bit frame sync, a 200-bit FICH, and a 720-bit payload: `40 + 200 + 720 = 960 bits = 480 symbols` `[YDS §4.1(1), Figures 4-7 and 4-8]`.

| Field | Bits | Function |
|---|---|---|
| FS (Frame Sync) | 40 (20 symbols) | Fixed sync word `0xD471C9634D` at the start of every frame `[YDS §4.2.1(3)]` |
| FICH (Frame Information CH) | 200 | Carries 32 information bits plus 168 check bits `[YDS §4.2.1(4), §4.5(1)]` |
| Payload | 720 | DCH/VCH/VeCH layout depends on frame type and FICH `DT`; see below |

### 4.1 Frame types and payload layouts

A transmission is a sequence of Header frames (HC), one or more Communication frames (CC), and a Terminator frame (TC), each 100 ms `[YDS §4.1(1), Figures 4-1, 4-6]`. The frame kind is identified by the FICH Frame Information (`FI`) field (`00` HC, `01` CC, `10` TC); HC and TC share the same physical layout `[YDS §4.2.1(1)]`.

| Frame / mode | FICH `FI` / `DT` | 720-bit payload organization | Voice content |
|---|---|---|---|
| HC, TC | `FI = 00` / `10` | Five pairs of `DCH-1(72) + DCH-2(72)` = 360 + 360 bits; carries callsign data (CSD) in HC/TC | None |
| CC, V/D mode type 1 (`DN`) | `FI = 01`, `DT = 00` | Five pairs of `DCH(72) + VCH(72)` = 360 + 360 bits | Five 20 ms blocks; each VCH 72 = 49 voice + 23 FEC bits; 360 voice bits per frame |
| CC, V/D mode type 2 (`DN`) | `FI = 01`, `DT = 10` | Five blocks of `DCH(40) + VCH(72) + VeCH(32)` = 200 + 360 + 160 bits | Five 20 ms blocks; 49 voice bits expanded to 104 protected bits and split 72/32 across VCH/VeCH |
| CC, Data FR | `FI = 01`, `DT = 01` | Five pairs of `DCH-1(72) + DCH-2(72)`; each 360-bit DCH carries 160 data + 200 check bits; no repetition of blocks | None |
| CC, Voice FR (`VW`) | `FI = 01`, `DT = 11` | Five `VCH(144)` = 720 bits; each VCH = 88 voice + 56 FEC bits | Full-rate voice, 720 bits per 100 ms; the first CC0 after HC is a sub-header carrying CSD3 and only two full VCH blocks |

`DN` is the radio product label for normal V/D digital operation; the wire format is selected by FICH `DT = 00` or `10`. `VW` is the product label for Voice FR (`DT = 11`). Data FR is `DT = 01`. Implementations must dispatch on FICH fields, not on a claimed product label.

### 4.2 FICH summary

The 32 FICH information bits are a compact frame header. For decoding, the field set is: frame type (`FI`), callsign type (`CS`), call mode (`CM`), block number/total (`BN`/`BT`), frame number/total (`FN`/`FT`), reserved bit, wide/narrow deviation (`Dev`), message routing (`MR`), VoIP path, data type (`DT`), squelch type (`SQL`), and squelch code (`SC`) `[YDS Figure 4-9, Table 4-1]`. This document intentionally does not reproduce the full field-value tables.

FICH coding chain `[YDS §4.5(1), Figures 4-24–4-26, Appendices A–B]`:

1. Append a 16-bit CRC to the 32 information bits (polynomial `x^16 + x^12 + x^5 + 1`, all-zero initial state, final inversion).
2. Split the resulting 48 bits into four 12-bit groups and encode each with extended Golay `(24,12,8)` to 24 bits (96 bits total).
3. Append four fixed zero tail bits, then apply rate-1/2 convolutional coding with constraint length 5 (`G1 = x^4 + x^3 + 1`, `G2 = x^4 + x^2 + x + 1`), reading `G1` then `G2` alternately, producing 200 coded bits (100 dibits).
4. Interleave the dibits with block length M = 5 dibits and depth N = 10 over the 20 symbol positions.

DCH units use a related CRC-16/convolutional/interleaver chain (160 data bits for HC/TC/type-1/Data FR; 80 data bits for type-2 CC), with block lengths 9×20 and 5×20 dibits respectively `[YDS §4.5(2), Figures 4-30–4-31]`. Full FICH and DCH decoders belong to the optional YSF pack, not the resident detector.

### 4.3 Frame synchronization rules

`[YDS §4.6–4.7]` specifies:

- Before the first CC, the transmitter may repeat HC; the recommended HC count is `N0 = 1`.
- Synchronization is established after `N1` consecutive frame-sync symbols are received; the recommended value is `N1 = 1`.
- Synchronization is lost after `N2` consecutive frame-sync symbols are missed; the recommended value is `N2 = 4`.
- If sync is lost during a call, or if moving from HC to CC fails, the receiver must autonomously reacquire sync on the channel.

The resident detector applies a stricter confirmation rule than `N1 = 1`: see §5. A full framer should still implement the `N2 = 4` loss rule once locked inside the YSF engine.

## 5. RT-4D Feasibility and Resident VFO Signature Detector

### 5.1 Existing symbol source

The patched HF6853 calibration RX path already delivers hard decision dibits at 4800 sym/s, packed four dibits per byte (first symbol in bits 7–6), in `5F 5F 00 26 D1 06 <36 bytes> 55 AA` records `[RF-PATCH]`. Each record carries 144 symbols (30 ms), and the stream is the same 4FSK decision domain used for DMR/P25/NXDN. It is not yet calibrated for YSF-specific wide/narrow C4FM levels: P25/NXDN/DMR validation proves the transport and general slicing path, not the exact ±450/±1350 Hz and ±900/±2700 Hz decision thresholds or polarity that a YSF transmitter produces. Those are bench gates.

### 5.2 Resident detector behavior (`boards/rt4d/vfo_detect.c`)

The resident YSF detector is a signature recogniser only, resident in the baseline image `[RF-VFO]`:

- Each incoming hard dibit shifts into a 48-bit sliding register (24 symbols, newest in bits 1–0). The low 40 bits are compared as a packed word against the 40-bit FS `0xD471C9634D`.
- The comparison accepts up to **4 bit errors** (`RT4D_VFO_YSF_SYNC_ERRORS = 4`) across the 40 bits. This is Hamming distance on the packed value, not a symbol-error count.
- A first match creates a candidate. The detector requires a second FS **480 symbols (100 ms) later**, with spacing tolerance ±2 symbols (`RT4D_VFO_SYNC_SPACING_TOL = 2`), before confirming lock. This rejects isolated payload look-alikes and noise.
- After lock, matching FS occurrences at the 480-symbol cadence refresh the lock and hold timer. The detector does not parse FICH, DCH, VCH, or VeCH, and contains no vocoder or YSF engine.
- The detector is constant-time and resident: a fixed-width 48-bit shift/compare per symbol with fixed candidate slots, no heap, no flash access, no FEC, and no variable-length frame buffer.

### 5.3 Controller and UI/pack boundary

The controller in `boards/rt4d/vfo_auto.c` treats YSF as an extended mode `[RF-VFO]`, `[RF-FEAS]`:

- A confirmed YSF lock sets state `RT4D_VFO_AUTO_DETECTED` and raises event `RT4D_VFO_AUTO_EV_DETECT` (`0x100`). No automatic mode swap, flash write, or pack load occurs during VFO acquisition.
- The UI prompt is intended to name the detected mode and offer the optional compressed pack `Radio/YSF` (YSF framing, FICH/FEC and voice path). The pack loads only on explicit user OK, after CRC/version/API validation; Cancel/Back keeps the baseline. The prompt and loader are not yet wired.
- While detected, the calibration symbol stream stays running and later syncs refresh the hold timer. On expiry the controller returns to acquire via `vfo_auto`; the default hold is **10 s** (`RT4D_VFO_HOLD_MS_DEFAULT`). The UI should not display YSF voice as active during this detected-only stage.
- Measured resident cost of adding the YSF/M17/D-STAR detectors together on the current Development RT-4D build was +612 B flash and +24 B RAM, leaving limited baseline headroom; the optional pack and any real YSF decoding must fit separately (§7).

## 6. Voice and Codec

### 6.1 Air-interface voice coding

`[YDS §4.2.1(7)]` and `[YDS §4.4(7)]` name DVSI AMBE+2 variants as the voice codec:

| Mode | Codec / rate named in `[YDS]` | Per-20 ms channel unit |
|---|---|---|
| V/D type 1 (`DN`) | AMBE+2 Enhanced Half-Rate (3600 bit/s channel; 2.45 kbit/s voice + 1.15 kbit/s FEC) | 49 voice bits + 23 FEC bits = 72-bit VCH |
| V/D type 2 (`DN`) | Same 49-bit half-rate voice payload with extra weak-field protection | 27+22 bits expanded by repetition/majority into 104 bits, interleaved and split into VCH 72 + VeCH 32 |
| Voice FR (`VW`) | AMBE+2 Enhanced Full-Rate (7200 bit/s channel; 4.4 kbit/s voice + 2.8 kbit/s FEC) | 88 voice bits + 56 FEC bits = 144-bit VCH |

The repository contains no licensed DVSI codec, binary, or table. AMBE+2 is a proprietary codec; clean-room framing work does not grant codec rights.

### 6.2 Candidate HF6853 module vocoder tap

The HF6853 baseband already contains a vocoder for stock DMR. The documented/mock `0x68` command contract exposes a possible way to keep compressed voice inside the module rather than implement a codec on the AT32 `[RF-MOCK]`:

| Command | Direction / meaning | Payload |
|---|---|---|
| `0x52` | Host → module: enable or disable module→host voice upload while calls are active | 1 byte: on/off |
| `0x53` | Host → module: enable or disable host→module voice download and local playback | 1 byte: on/off |
| `0x54` | Module → host when `0x52` is enabled, or host → module when `0x53` is enabled | 9 bytes (72 bits) of compressed vocoder data |

The 9-byte length matches one 72-bit half-rate channel unit, which makes the tap attractive for `DN`/V/D voice. **This is only a hypothesis and a mock contract.** It is not silicon-confirmed, and it must be validated on an actual HF6853 module before any YSF voice claim. Validation must determine at least:

- whether the module's vocoder mode can be selected or is fixed to DMR's half-rate format, and whether its 9-byte output is YSF/AMBE+2-compatible;
- bit order, byte order, frame cadence (one 9-byte frame per 20 ms), and whether FEC (the 23 bits) is generated/checked by the module or must be handled by the AT32;
- how `0x54` uploads/downloads interact with stock DMR call state, `0x52`/`0x53` enable timing, and the calibration RX stream;
- whether the module can be used for receive only while the AT32 feeds received YSF channel frames back for playback, or vice versa.

If the tap passes, voice stays on the module and no DVSI code enters the repository. If it fails, an alternate licensed hardware/software codec or a separately reviewed open-codec path is required; licensing and patent review must precede integration. `VW`/Voice FR uses a different, wider 144-bit/20 ms payload and is not covered by the 9-byte `0x54` tap; it needs separate handling. V/D type 2 needs deinterleaving and majority decoding of VCH+VeCH before the 49 voice bits can be recovered. Data FR carries no voice.

## 7. Open Questions and Bench Validation Gates

| Gate | What must be verified | Pass condition before relying on it |
|---|---|---|
| HF6853 C4FM slicing | Wide (±900/±2700 Hz) and narrow (±450/±1350 Hz) hard-dibit thresholds, polarity, and level mapping on a real HF6853 | Sliced symbols match known YSF RF captures at both deviation sets; threshold calibration is recorded |
| Real YSF transmit capture | Off-air capture from a user YSF transmitter (the bench RT-4D only receives), including HC/CC/TC and both wide/narrow if available | FS occurs every 480 symbols with correct bit order; payload correlation confirms the frame layout |
| Sync error tolerance | 4-bit-error acceptance, second-sync confirmation, 480-symbol spacing ±2 symbols, false-lock rate on noise/analog FM/payload | Host vectors pass and live capture locks reliably without false locks; compare with `[YDS]` N1=1/N2=4 behavior |
| FICH decode prototype | CRC-16, Golay(24,12,8), convolutional/tail/interleave chain from §4.2 on captured FICH symbols | Decoded FI/DT/Dev/FN/FT are stable and consistent across a real transmission |
| VCH/DCH decode prototype | DCH FEC and VCH/VeCH extraction, including type-2 majority decode | 49-bit half-rate blocks align at 20 ms and survive the expected channel errors |
| HF6853 vocoder tap | `0x52`/`0x53`/`0x54` on real hardware: format, cadence, bit order, compatibility with YSF channel frames | A captured YSF voice frame can be played through the module, or module-generated voice matches YSF framing; currently mock-only |
| Optional pack RAM/CPU/flash | Size and runtime of `Radio/YSF` (framer, FICH/DCH FEC, voice bridge) on AT32F423 | Fits flash/RAM headroom with measured stack/CPU margin; no regression to baseline radio |
| Overlay loader and UI | CRC/version/API validation, expansion, power-loss recovery, visible prompt and failure fallback | Only explicit user OK loads the pack; failure stays on baseline with an error; no pack swap during acquisition or a call |
| TX paths | YSF C4FM deviation, RRC α=0.2 shaping, TX audio/vocoder path | Out of scope for the receive-only bench radio; no TX claim or implementation is made |

## 8. Licence and Notice Summary

- RadioFoundry specifications and original implementation code, including this document, are **MIT**.
- Yaesu Musen's *Amateur Radio Digital Standards* is a **reference-only** vendor document with no open licence stated. No Yaesu code, firmware, or substantial text/tables are redistributed here.
- No DVSI AMBE+2 binaries, source, or codebook tables are included. The HF6853 module is vendor hardware/firmware; vendor firmware images remain all-rights-reserved, are user-supplied, and are not redistributed by this repository.
- The Lyra GPL-3.0-or-later tree and other GPL digital-voice implementations were not used to author this specification and must not be copied into the MIT tree. See [README.md](README.md) for the project boundary and disclosure.
- Any future codec, table, or overlay component must carry its own verified licence and attribution notice; absence of a notice means it is not approved for integration.
