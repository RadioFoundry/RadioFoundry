# RT-4D experimental data modes: review, constraints and phased plan

Status: **design review / roadmap only**, no implementation claimed. This note captures the
internal design discussion around a RadioFoundry-specific weak-signal LDPC data mode and
wideband "rapid data" mode, corrects hardware assumptions against the current RT-4D
evidence, and sets a safe order of work. It does not change the standard-mode scope
(DMR/P25 Phase 1/NXDN/M17/YSF/D-STAR); these would be new, non-interoperable modes between
nodes running the same RadioFoundry implementation.

## 1. Sources and clean-room boundary

- Internal engineering discussion (2026-12-14) about adaptive multi-rate data, soft-decision
  FEC, wideband operation and slow FHSS. No third-party implementation code was supplied
  with that discussion.
- RadioFoundry RT-4D hardware/port notes (MIT): HF6853 24 kSa/s audio/demod path,
  calibration RX/TX cave work, BK4819 control, memory measurements and mode/profile policy.
- Public modulation/FEC concepts (CPFSK, GFSK/4FSK, short-block QC-LDPC, polar codes, CRC,
  AES-CTR, KISS/ATAK CoT) are cited as protocol/algorithm facts only. Do not copy GPL
  FreeDV/Codec2 LDPC tables or GPL modem implementations into this MIT tree; Codec2 itself
  is LGPL-2.1 and remains a separately noticed component if used for voice.

## 2. Corrected hardware constraints

The original brainstorm assumed more headroom than the current RT-4D platform provides.
These are the constraints any design must respect until a bench measurement says otherwise.

| Constraint | Verified/current understanding | Design consequence |
|---|---|---|
| HF6853 discriminator sample rate | 24 kSa/s audio/demod path (5 samples per 4800-symbol symbol, 10 per 2400-symbol symbol); Nyquist baseband ~12 kHz | 4800 sym/s 4FSK is the practical 4-level ceiling at 24 kSa/s. 9600 sym/s 4FSK gives only 2.5 samples/symbol and is not viable without a validated 48 kSa/s path. |
| 25 kHz / 19.2 kbps rapid mode | Not supported as assumed by 24 kSa/s. BK4819 has 20/25 kHz IF filter options, but the baseband capture path is the bottleneck. | Treat a wide 9600 sym/s 4FSK mode (~13 kbps net with rate-3/4 LDPC) as a **stretch** requiring 48 kSa/s ADC/DAC validation (or another demod path) and RF filter/PA testing. Do not promise 25 kHz/13 kbps on current 24 kSa/s evidence. |
| Host/module UART | AT32 USART3/USART6 at 115200 bps (~11.5 kB/s). Raw 24 kSa/s 16-bit PCM = 384 kbps does not fit. | Use packed hard dibits or 8-bit soft symbols at symbol rate: 4800 sym/s x 8 bit = 38.4 kbps fits with framing; hard dibits are only 9.6 kbps. |
| Soft symbols | Current RX cave/harness path is the `5F 5F` framed hard threshold/dibit stream; soft-symbol tap is not yet hardware-proven. | Build a soft-symbol/LLR tap only after the existing RX harness is validated on hardware. Host prototype can start from ideal/simulated soft symbols now. |
| TX shaping/path | Current TX cave is zero-order-hold style; RRC/C4FM shaping and the raw-symbol path through `0xB5`/DAC are still open. | Fast 4FSK and CPFSK TX need shaped modulation and the `0xB5` trace/bench validation. Bench radio is receive-only; no RF TX from it. |
| RF control | AT32 directly drives BK4819 over its 3-wire SPI, so the HF6853 `0x61` write whitelist is not needed for AT32-side filter/register changes. | BK4819 6.25/12.5/20/25 kHz filter selection is an AT32-side question; calibration-group limits of `0xBE`/`0xB5` still need the RF path resolved. |
| RAM/flash | Current Development RT-4D image has only ~0.5 KB free RAM and ~4.9 KB free flash before UI changes. LDPC state, soft demod, AES, framing, and optional Codec2 need several KB. | Make experimental data a compressed optional mode pack (loaded only when selected/confirmed), not baseline. Firmware table/code size must be measured after UI simplification. |
| Licensing | Codec2 is LGPL-2.1; FreeDV/LDPC tables and many modem implementations are GPL; DVSI/AMBE is proprietary. | Use self-authored framing/FEC from written specs; any third-party table/code requires license review and a separate notice. Keep vendor/AMBE blobs out of the MIT tree. |
| Regulation | AES-encrypted data is generally not permitted on US amateur bands under Part 97; FHSS on Part 90 business channels is not allowed and amateur spread-spectrum rules are band-specific. | Keep encrypted/custom modes on authorized experimental/Part 15/Part 97-compliant links; do not treat FHSS or encrypted amateur operation as a default feature. |

## 3. Candidate profiles (targets, not measured results)

| Profile | Waveform | FEC/framing | Target net payload | Status / gate |
|---|---|---|---|---|
| **Robust (Mode R)** | 2400 sym/s binary CPFSK, 6.25/12.5 kHz IF, soft LLRs | Rate 1/2 short QC-LDPC (e.g. N=512, K=256) + CRC-16; sync/preamble | ~0.8-1.1 kbps | First prototype; data first (KISS/ATAK CoT), optional Codec2 voice later |
| **Fast (Mode F)** | 4800 sym/s 4FSK/C4FM, RRC alpha 0.5, 12.5 kHz | Rate 3/4 short QC-LDPC (e.g. N=512, K=384) + CRC-16 | ~6-6.5 kbps | After Mode R and soft/hard symbol tap validation |
| **Wide (Mode W, stretch)** | 9600 sym/s 4FSK, 20/25 kHz IF, 48 kSa/s capture path | Rate 3/4 QC-LDPC, burst framing | ~13 kbps if 48 kSa/s is proven | Hardware gate first; not promised on 24 kSa/s |
| **Slow FHSS overlay** | Mode F/R bursts hopped across a channel list via direct BK4819 SPI (~10-20 hops/s) | AES-CTR hopping sequence with sync preamble | Adds ~10-25% overhead | Last; regulatory and timing gates, not on Part 90, not on encrypted amateur links |

Throughput figures are planning estimates only and assume continuous one-way bursts with
CRC/sync included; half-duplex turnaround, ACK/retry and frame size reduce them. The
Shannon-limit claims from the original brainstorm (1-2 dB) are optimistic for N=256-1024
short blocks with min-sum decoding; expect a few dB more and measure the waterfall.

## 4. FEC / modem prototype direction

1. **Data first, no vocoder.** Prototype KISS/CoT-style frames with preamble, length,
   CRC-16 and sequence bits. Validate block error rate vs. Eb/N0 on host.
2. **Short QC-LDPC.** Use an int8/uint8 normalized min-sum decoder with Cortex-M4 SIMD
   friendly operations. Start with a deterministically generated base matrix documented
   in-tree (or a standard table only after license/patent review); do not copy GPL tables.
   Measure N=512 rate 1/2 and 3/4 complexity and RAM before target integration.
3. **Soft CPFSK/4FSK demod.** Host model: 24 kSa/s discriminator input, matched filter,
   timing/DC-offset tracking, output quantized LLRs. Later map to the HF6853 soft-symbol
   tap once available; keep hard-dibit fallback for initial bring-up.
4. **AES-256-CTR and hopping** are separate layers above the modem. Encryption adds
   counter/nonce/auth-tag overhead; hopping is not part of the first prototype.

## 5. Recommended priority (from the wider data/system review)

Before custom LDPC/FHSS/wideband, cheaper interoperable data paths are worth completing:

1. **DMR SDS / telemetry over the existing DMR PHY + AES path** for ATAK/CoT/position
   payloads (existing DMR stack and key plumbing; needs UI/memory review).
2. **APRS over FM** (1200 AFSK / 9600 G3RUH) for existing APRS ecosystem and GPS/telemetry;
   verify the AT32/HF6853 audio tone path.
3. **BK4819 hardware 2-FSK telemetry** (1200/2400 bps via direct AT32 SPI) for simple
   low-CPU Foxhunt/DF beacons.
4. **Mode R custom robust data** on the soft-symbol tap (host model first, then on-device
   optional pack); add Codec2 weak-signal voice only after data works.
5. **Mode F fast 4FSK**, then **Mode W wideband** only after the 48 kSa/s path is proven.
6. **Slow FHSS** last.

## 6. Proof gates

| Gate | Method | Pass condition |
|---|---|---|
| LDPC host codec | Self-contained host test with known codewords, error injection, waterfall vs Eb/N0 | Bit-exact encode/decode; measured iteration/cost and memory |
| Soft symbol path | Prototype tap from HF6853 demod/audio path with framing and sequence header | Captured LLRs/soft symbols at symbol rate over 115200 without loss |
| CPFSK/4FSK demod | Host modem over synthetic and real captures | Timing/DC recovery and BER meet target at planned SNR |
| TX path | Trace `0xB5` raw-symbol/DAC route, shaped CPFSK/4FSK burst on bench with dummy load/authorized test | Receive-only bench constraint respected until explicit TX testing is authorized |
| Pack integration | Optional compressed data pack with CRC/version/API checks and Radio fallback | No baseline RAM/flash regression; pack load only on explicit selection |
| Licensing/regulatory review | Audit FEC tables, Codec2 boundary, encryption/FHSS use | MIT-clean tree; notices and operating constraints documented |

## 7. Relation to the multi-mode profile architecture

Experimental data modes should use the same profile/pack mechanism as `Radio/YSF`,
`Radio/M17` and `Radio/D-STAR`: a resident baseline plus an optional compressed pack,
fixed API, CRC/version validation, and fallback to `Radio` on failure. They are not
standard VFO-detectable protocols; a later revision may add a tiny preamble signature if
automatic detection of experimental data bursts is useful, but no pack swap should occur
during VFO acquisition or an active call.
