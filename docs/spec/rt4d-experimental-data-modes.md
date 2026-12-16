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

### 2.1 Possible ways around the 24 kSa/s capture ceiling

No software interpolation can recover baseband content above the 12 kHz Nyquist limit of a
24 kSa/s real stream. A real bypass therefore has to change the sampler, use a different
hardware demodulator, or use a waveform that fits inside 24 kSa/s.

| Option | What changes | Best-case capability | Gates / risks |
|---|---|---|---|
| **1. Enable 48 kSa/s on the HF6853 audio ADC/DAC** | Verify BK7252 audio-codec support for 48 kSa/s; retune clocks, staging block size (480 samples/10 ms instead of 240), ring/pointers and cave block geometry; update the emulator model. | 5 samples/symbol at 9600 sym/s 4FSK; 24 kHz Nyquist enough for ~14.4 kHz RRC alpha-0.5 occupied bandwidth; ~13 kbps net with rate-3/4 LDPC is the stretch target. | Audio codec analog bandwidth/anti-alias filtering, discriminator flatness, DMA/CPU headroom, 20/25 kHz IF filter and deviation calibration, cave size. UART must carry quantized results: 2-bit LLRs per coded bit at 19.2 kbps = 38.4 kbps fits; 4-bit LLRs = 76.8 kbps plus framing is tight at 115200. |
| **2. Use the BK4819 internal FSK modem via direct AT32 SPI** | Configure the BK4819 2-FSK/4-FSK modem registers over the AT32's existing 3-wire SPI instead of routing through the HF6853 audio ADC. | Potentially 1200/2400 bps (and maybe 4800/9600 bps 2-FSK, depending on the chip's engine) independent of the HF6853 sample limit. | Verify BK4819 datasheet/registers (0x58-0x5F, 0x43 filters) and achievable rates; likely not a 13 kbps path; TX deviation/shaping and RX filter tuning still need bench work. |
| **3. Intermediate 6000 sym/s 4FSK at 24 kSa/s** | Widen the symbol rate beyond 4800 in the HF6853 cave: 4 samples/symbol, ~9 kHz RRC alpha-0.5 occupied bandwidth fits 12 kHz Nyquist; update stride/timing/threshold caves and emulator. | 12 kbps raw, roughly 8-9 kbps net with rate-3/4 LDPC, without a 48 kSa/s change. | Only 4 samples/symbol; requires discriminator/audio passband flat enough near ~4.5 kHz, reliable 4-level slicing and timing recovery; no 25 kHz channel benefit. |
| **4. Hardware discriminator/audio tap to AT32 ADC** | Board rework/test-point tap from the BK4819 discriminator or FSK output to an AT32 ADC input or external sampler. | Could sample 48 kSa/s or more directly on the AT32, bypassing HF6853 audio staging entirely. | Not a stock-board feature; needs schematic/test-point confirmation, analog buffering/anti-alias, and a new software demod path. Bench prototype only. |
| **5. 9600 bps two-level G3RUH/CPFSK at 2.5 samples/symbol** | Use the existing 24 kSa/s stream with interpolation/timing recovery for a two-level 9600 bit/s waveform. | Raw 9600 bit/s, comparable to 4800 sym/s 4FSK; not a route to >9600 bit/s. | 2.5 samples/symbol is marginal; only worth testing if 2-level is needed for robustness or the HF6853 slicer proves unsuitable at 4 levels. |

Recommended investigation order: check option 2's BK4819 capabilities (fastest, independent of
HF6853), test option 1's 48 kSa/s audio path (best wideband ceiling), and keep option 3 as a
lower-risk intermediate 24 kSa/s experiment. Options 4/5 are fallbacks, not baseline plans.

**48 kSa/s support already visible in the platform evidence:**

- The BK7252 audio block's `AUDIO_CONFIG` field selects 8/16/44.1/48 kSa/s for ADC and DAC
  independently (`SAMPLE_RATE_48K = 3` in the audio register map), and the SDK has explicit
  `audio_adc_set_sample_rate(48000)` / `audio_dac_set_sample_rate(48000)` paths. The current
  HF6853 stock firmware chooses the manual-fractional 24 kSa/s ADC divider
  (`ADC_FRACMOD = 0x021DAAAA`); the same routine contains the other rate branches, so the
  sample-rate configuration is not a hardware dead end.
- BekenEmulator already models the audio FIFO/rate block with field selections for
  8/16/44.1/48 kSa/s and manual fractional dividers on both ADC and DAC, and its tests cover
  the 48 kSa/s selection and independent ADC/DAC rates. Emulator-only experiments can
  therefore validate the cave/geometry changes before any hardware flash.
- What still has to be built/proven: a calibration-RX-only switch to 48 kSa/s (without
  changing stock DMR at 24 kSa/s), adjusted ADC staging/GDMA/ring geometry for 480-sample
  10 ms blocks, an extended RX cave for 5 samples/symbol at 9600 sym/s (or 10 samples/symbol
  at 4800), 4-bit/8-bit soft-symbol UART framing, and bench verification of the analog
  discriminator/audio passband and BK4819 20/25 kHz IF/deviation settings.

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

## 3.1 Maximum practical data-rate envelope

All net figures are **payload estimates** after sync/preamble, CRC-16, link header and
short-block FEC overhead for continuous one-way bursts. They exclude ARQ/retries and
half-duplex turnaround; encryption/FHSS overhead reduces them further. Assumptions: short
QC-LDPC N=512, about 32 bits of CRC/header per information block, RRC alpha 0.5 for 4FSK.

| Path | Waveform / rate | Raw line rate | FEC | Estimated net payload | Status |
|---|---|---:|---|---:|---|
| 24 kSa/s baseline, robust | 2400 sym/s 2-level CPFSK, 6.25/12.5 kHz | 2.4 kbps | rate 1/2 | **~0.9-1.1 kbps** | Best range/robustness; host prototype next |
| 24 kSa/s baseline, fast | 4800 sym/s 4FSK, 12.5 kHz | 9.6 kbps | rate 3/4 | **~6.0-6.6 kbps** | Practical validated-rate ceiling at 24 kSa/s |
| 24 kSa/s intermediate | 6000 sym/s 4FSK, 4 samples/symbol | 12.0 kbps | rate 3/4 | **~8.0-8.3 kbps** | Cave/analog-passband experiment; 4 sps margin small |
| 48 kSa/s target | 9600 sym/s 4FSK, 5 samples/symbol, 20/25 kHz | 19.2 kbps | rate 3/4 | **~12.5-13.2 kbps** | Main wideband target; hardware/analog gates |
| 48 kSa/s high-SNR stretch | 9600 sym/s 4FSK with rate 7/8 or longer blocks | 19.2 kbps | rate 7/8 | up to **~15-16 kbps** | Higher SNR/longer blocks; short-block N=512 rate 7/8 may have poor waterfall |
| 48 kSa/s wide stretch | 12000 sym/s 4FSK, 4 samples/symbol, 20/25 kHz | 24.0 kbps | rate 3/4 | **~15.5-16.5 kbps** | 4 sps and ~14.4-16.2 kHz occupied BW; not a conservative target |
| 48 kSa/s high-SNR wide | 12000 sym/s 4FSK, 4 samples/symbol | 24.0 kbps | rate 7/8+ / light FEC | **~19-21 kbps** | 20-22 kbps needs near-uncoded/high-SNR; raw ceiling 24 kbps |
| 48 kSa/s extreme stretch | 16000 sym/s 4FSK, 3 samples/symbol | 32.0 kbps | rate 3/4 | **~20.5-22 kbps** | 3 sps and ~19.2 kHz occupied at alpha 0.2; marginal timing/Nyquist/analog, high-risk |
| 2 x 25 kHz aggregation | two alternating 9600 sym/s 4FSK channels | 2 x 19.2 kbps | rate 3/4 | **~22-24 kbps aggregate** | Time-sliced hopping; hop/sync overhead and latency, regulatory limits |
| BK4819 internal FSK | 2-FSK engine over AT32 SPI | engine-dependent (likely <=9.6 kbps) | rate 1/2-3/4 | likely **<=4-6.6 kbps** | Check datasheet/engine max rate; independent of HF6853 sampling |
| 2-level 9600 bps fallback | 9600 sym/s 2-level at 24 kSa/s (2.5 sps) | 9.6 kbps | rate 3/4 | ~6.0-6.6 kbps | Same raw rate as 4800 4FSK; not a speed gain |

**Practical answer:** with the current 24 kSa/s path, plan on **~6-6.6 kbps net** at
4800 sym/s 4FSK, with a possible **~8 kbps** intermediate at 6000 sym/s if the 4 samples/
symbol and analog passband hold up. With the 48 kSa/s HF6853 path, the primary target is
**~13 kbps net** at 9600 sym/s 4FSK with rate-3/4 LDPC (consistent with the earlier
"13-14 kbps rapid burst" goal); **~15-16 kbps net** is a high-SNR/4-sps stretch, not a
baseline promise. Raw channel rate at 9600 sym/s 4FSK is 19.2 kbps, so **20-22 kbps net
cannot come from 9600 sym/s 4FSK at all**: it requires either 12000 sym/s with very light
FEC/high SNR, a risky 16000 sym/s (3 sps) mode, or alternating at least two 25 kHz
channels.

UART note for 9600 sym/s 4FSK: there are 19.2 k coded bits/s. Sending 2-bit LLRs per coded
bit is 38.4 kbps (fits 115200 comfortably); 4-bit LLRs per coded bit is 76.8 kbps plus
framing (tight at 115200, so 2-3 bit LLR quantization or in-cave LLR compression is safer).

### 3.2 Wider than 25 kHz and multi-channel aggregation

- **Single wider channel (50/75/100 kHz):** not available on the stock RT-4D. The BK4819
  IF filter set tops out at 25 kHz, and a 48 kSa/s real discriminator stream gives a 24 kHz
  Nyquist limit (~24 kHz occupied bandwidth). Wider single-carrier operation would need a
  different RF/IF filter path and a higher sample rate or another receiver; it is not a
  firmware-only extension.
- **Alternating 2-4 x 25 kHz channels (time-aggregated hopping):** feasible in principle
  once the 48 kSa/s/25 kHz modem and direct AT32-to-BK4819 SPI retuning work. One RT-4D
  has one tuner and one half-duplex RF chain, so it can only use one 25 kHz channel at a
  time. It can send self-contained bursts on channel A, retune (~2-3 ms PLL hop via direct
  SPI; ~5-10 ms through the HF6853 UART), send the next burst on channel B, and so on.
  With both ends hopping in lockstep, aggregate throughput approaches N x per-channel net
  rate minus hop/guard/preamble overhead: roughly ~24 kbps for 2 channels, ~36 kbps for 3
  and ~48 kbps for 4 at ~13 kbps/channel with 100 ms dwells (~2-3% hop overhead per hop);
  shorter dwells, repeated sync/preamble and ARQ reduce this, and latency/block loss grows.
  Each burst must fit its own 25 kHz channel mask.
- **True simultaneous 2-4 channels:** needs multiple receivers/transmitters (for example
  several RT-4Ds or a multi-channel SDR/radio system coordinated by a host) and is outside
  the single-RT-4D feature set. It also does not make one RT-4D's instantaneous link wider.
- **Regulatory/spectral caveat:** channel aggregation/hopping does not create a wider
  emission; each hop must meet the authorized occupied bandwidth/power and hopping rules of
  the band. Part 90 business/LMRS channels cannot carry 25 kHz or spread-spectrum hopping;
  amateur use has band-specific bandwidth, encryption and spread-spectrum restrictions.

### 3.3 Are we limited to 4FSK?

No, 4FSK is a practical choice rather than a hard hardware limit, but the stock signal path
is limited to **constant-envelope frequency modulation**:

- The HF6853 calibration RX path exposes discriminator/frequency samples (hard dibits today,
  soft frequency samples later), not I/Q or amplitude samples. The AT32 has no raw I/Q or
  amplitude/phase observation of the RF signal. That rules out ordinary PSK/QAM/amplitude-
  based OFDM on the stock path without a hardware I/Q tap or external receiver.
- Within frequency modulation the family includes **2-level CPFSK/GMSK** (robust low-SNR
  modes), **4-level FSK/C4FM** (the current sweet spot, matching the HF6853 four-level
  slicer), and higher-order **M-ary FSK/CPM** (8-ary/16-ary constant-envelope formats) in
  theory. The BK4819 also has its own 2-FSK engine accessible over SPI.
- Higher-order FSK/CPM can raise bits/symbol in the same general channel, but at the cost of
  much tighter level spacing, higher SNR requirement, frequency-error sensitivity, timing/
  equalisation complexity, and non-standard framing. At a 48 kSa/s/25 kHz budget, an 8-ary
  mode would also face the same Nyquist/filter/timing limits as 4FSK; it is a research
  option after the 4FSK path is proven, not a shortcut around the sample-rate or RF limits.
- Therefore the modulation roadmap is 2-level CPFSK for range/robustness, 4FSK for the
  baseline and 25 kHz fast modes, and optional 8-ary/CPM investigation only if a single
  25 kHz channel must exceed the 4FSK rate envelope.

### 3.4 Raw physical-layer ceiling ladder on the RT-4D

Assuming 4FSK (2 bits/symbol), 48 kSa/s capture (24 kHz Nyquist), BK4819 25 kHz IF filter,
RRC alpha 0.2, and 115200 UART offload. "Net" assumes short-block QC-LDPC; raw rates are
before FEC and framing.

| Raw PHY rate | 4FSK symbol rate | Samples/symbol at 48 kSa/s | Occupied BW (alpha 0.2) | Practical assessment | Approx. net with rate-3/4 LDPC |
|---:|---:|---:|---:|---|---:|
| 8 kbps | 4 ksym/s | 12 | ~4.8 kHz | Easy; also works at 24 kSa/s (6 sps) | ~5.5-6 kbps |
| 16 kbps | 8 ksym/s | 6 | ~9.6 kHz | Comfortable 48 kSa/s target; fits 12.5/25 kHz | ~10.5-11 kbps |
| 24 kbps | 12 ksym/s | 4 | ~14.4 kHz | Feasible stretch; timing/analog margin smaller | ~15.5-16.5 kbps |
| 32 kbps | 16 ksym/s | 3 | ~19.2 kHz | Upper edge for 25 kHz/48 kSa/s; 3 sps is very tight for 4-level; 20-22 kbps net only with high SNR/light FEC or higher sample rate | ~20.5-22 kbps at high SNR |
| 40 kbps | 20 ksym/s | 2.4 | ~24 kHz | At/over the 24 kHz Nyquist edge and 25 kHz filter edge; 2.4 sps unusable for 4FSK | Not practical |
| 64 kbps | 32 ksym/s | 1.5 | ~38.4 kHz | Exceeds 25 kHz channel and 48 kSa/s Nyquist; needs 96 kSa/s+ and a wider RF/IF path or higher-order modulation | Not stock-hardware |

For 2-level CPFSK/GMSK the raw ceiling at a given symbol rate is half that of 4FSK, so it is
for robustness/range rather than maximum throughput. A 32 ksym/s 4FSK (64 kbps raw) or
wider single-carrier mode is outside the stock 25 kHz/48 kSa/s hardware limits; reaching it
would require a wider IF/ADC path (external/hardware-tapped SDR) or a higher-order
constant-envelope modulation that trades SNR margin and complexity for bits/symbol.

**Summary:** 8 kbps raw is trivial, 16 kbps raw is the comfortable 48 kSa/s high-rate target,
24 kbps raw is a feasible stretch, and 32 kbps raw is the practical 4FSK upper edge for a
25 kHz channel (and only marginal at 3 samples/symbol with 48 kSa/s). Anything above
~32-40 kbps raw on one channel needs wider RF/sampling hardware or higher-order modulation.

### 3.5 8FSK / 16FSK / 32FSK tradeoff

Higher-order FSK is the constant-envelope way to get more bits per symbol (8FSK = 3,
16FSK = 4, 32FSK = 5 bits/symbol), but it is not a free multiplicative speedup on a fixed
25 kHz/48 kSa/s channel:

- For a fixed outer frequency deviation/occupied bandwidth, adding levels shrinks the
  spacing between adjacent levels. Moving 4 -> 8 levels shrinks spacing by roughly 2.3x
  (~7 dB less noise/frequency margin); 16 levels by ~5x (~14 dB); 32 levels by ~10x
  (~20 dB) before adding complex sequence detection/equalisation.
- Keeping the same level spacing instead expands the frequency span. At 4800 sym/s and
  h=1/3, 8FSK outer deviation is ~+/-5.6 kHz (span ~11.2 kHz) and 32FSK would span
  ~+/-24.8 kHz, already outside the 24 kHz Nyquist/25 kHz IF budget before pulse-shaping
  sidebands. Increasing symbol rate to recover throughput scales the deviation further
  outside the channel.
- Orthogonal M-ary FSK has spectral efficiency log2(M)/M, which gets worse above 4 levels;
  non-orthogonal low-h M-ary CPFSK stays inside bandwidth only by accepting overlapping
  symbols, inter-symbol interference, sequence/Viterbi detection, higher SNR and high
  sensitivity to carrier/frequency error.
- Practical examples: 8FSK at 4800 sym/s gives only 14.4 kbps raw (less than 4FSK at
  9600 sym/s = 19.2 kbps raw); 8FSK at 9600 sym/s gives 28.8 kbps raw but needs roughly
  double the deviation/bandwidth and leaves little/no 25 kHz margin. 16FSK/32FSK at useful
  symbol rates are not realistic on the stock 25 kHz/48 kSa/s path.

Conclusion: 4FSK is the practical sweet spot for this hardware. 8-ary/CPM is at most a
high-SNR research branch with sequence detection, not a way to guarantee 20-22 kbps inside
one 25 kHz channel. Higher rates are more practically reached by 4FSK at 12000-16000 sym/s
(with light FEC/high SNR) or by alternating two 25 kHz channels.

### 3.6 PSK, combined frequency/phase, CDMA and other higher-rate schemes

- **PSK / QAM / ordinary OFDM:** these encode information in carrier phase and/or amplitude,
  so the receiver needs coherent I/Q (amplitude and phase) samples. The stock RT-4D exposes
  only the HF6853's discriminator/frequency stream to the AT32 (hard dibits today, soft
  frequency samples later), not raw RF/IF I/Q. Ordinary PSK/QAM/OFDM therefore requires a
  hardware I/Q tap or external SDR/receiver and is not a stock-firmware option.
- **Simultaneous frequency and phase shift:** a constant-envelope modulation that varies
  frequency while keeping phase continuous is **CPM** (continuous-phase modulation).
  GMSK (used by D-STAR) and GFSK/4FSK with pulse shaping already belong to this family;
  the discriminator observes instantaneous frequency, whose integral gives phase. More
  elaborate constant-envelope formats (multi-h CPM, shaped-offset QPSK/SOQPSK, tamed-FM
  variants) are technically compatible with a frequency discriminator in principle, but
  need coherent sequence/Viterbi detection, accurate frequency/phase tracking and much
  more DSP. Their spectral-efficiency gain over a well-designed 4FSK/CPM link is modest
  (roughly similar order, not a 2x jump), and they are non-standard for this application.
  Arbitrary PSK+FSK with phase jumps is not constant-envelope and needs I/Q sampling.
- **CDMA / DSSS:** classic CDMA spreads each user's symbols across a much wider bandwidth
  using chip-rate BPSK/QPSK, requiring I/Q and chip timing; it is a multi-user multiple-access
  scheme, not a way to multiply one link's rate inside 25 kHz. With only ~24 kHz of
  discriminator bandwidth, the spreading factor is tiny and capacity is shared, not
  increased. FH-CDMA/time-frequency hopping across several 25 kHz channels can share or
  aggregate spectrum, but that is the multi-channel hopping option above (and has
  regulatory limits), not single-channel high-rate CDMA.
- **Other higher-rate schemes:** MIMO needs multiple RF chains/antennas; carrier aggregation
  needs multiple channels or a wider RF chain; higher-order QAM/APSK/OFDM need linear I/Q
  hardware and a linear PA. None fits the stock single-BK4819/discriminator path. The
  practical single-channel route remains 4FSK/CPM (2-level for robustness, 4-level for
  high rate, 8-ary/CPM as a high-SNR research branch), with multi-channel hopping or a
  hardware I/Q tap as the escalations beyond that.

### 3.7 Two design points: robust weak-signal vs short-range maximum rate

**Robust / long-range profile (limited SNR, narrowband):**

| Item | Choice | Reason |
|---|---|---|
| Modulation | 2-level CPFSK/GMSK, 2400 sym/s (ultra fallback 1200 sym/s) | 2-level avoids the ~3 dB penalty of 4FSK at low SNR; 10 sps at 24 kSa/s (20 at 48 kSa/s) gives easy timing recovery |
| IF/bandwidth | 6.25 kHz (or 12.5 kHz) BK4819 filter; GMSK BT ~0.3, h=0.5, ~600 Hz peak deviation at 2400 sym/s | Narrow occupied bandwidth and better sensitivity |
| FEC | N=512 rate-1/2 QC-LDPC (rate-1/3 option for worst links) + CRC-16, soft LLRs | Best coding gain within short-block budget; data first, Codec2 700C/1200 only later if desired |
| Raw / net | 2.4 kbps raw -> ~0.9-1.1 kbps net (1200 sym/s ultra: ~0.45-0.55 kbps) | Long-range ATAK CoT/beacons/telemetry or low-rate voice |
| Hardware path | Existing 24 kSa/s HF6853 stream is enough; optional soft-symbol tap improves LLR quality | No 48 kSa/s/25 kHz dependency |
| Acquisition | Long preamble/sync (e.g. 64-256 symbols) with frequency-offset and DC tracking; adaptive fallback from 4800/2400/1200 sym/s | Lower SNR and crystal drift require robust sync |

**Short-range maximum-rate profile (high SNR, 25 kHz channel, 48 kSa/s path):**

| Tier | Waveform | Raw PHY | FEC | Estimated net | Risk |
|---|---|---:|---|---:|---|
| Conservative max (first target) | 4FSK, 12000 sym/s, 4 sps, RRC alpha 0.2 | 24 kbps | rate 3/4 QC-LDPC, longer blocks (N=1024) | **~16-17 kbps** | Medium: 4 sps, ~14.4 kHz occupied, analog/discriminator passband and 25 kHz filter |
| High-SNR burst | 4FSK, 12000 sym/s, 4 sps | 24 kbps | rate 7/8 or light FEC (large blocks) | **~19-20 kbps** | High SNR only; short range; weaker FEC margin |
| Aggressive max (stretch) | 4FSK, 16000 sym/s, 3 sps, RRC alpha 0.2 | 32 kbps | rate 3/4 QC-LDPC | **~20.5-22 kbps** | High: 3 sps timing, ~19.2 kHz occupied near Nyquist/filter edge; needs very clean signal and strong equal/timing recovery; 96 kSa/s would help if real silicon supports it |
| 2-channel fallback | 2 x 9600 sym/s 4FSK, alternating 25 kHz channels | 2 x 19.2 kbps | rate 3/4 | ~22-24 kbps aggregate | Medium/high system complexity: hop timing, sync, latency; regulatory limits |

For both design points: use KISS/ATAK CoT-style framed data first; add Codec2 only after the data modem works.
A rate-adaptive link should try the max-rate profile, fall back to 12 ksym/s and then to the robust
2400 sym/s profile on CRC/frame failure, so short-range bursts run fast and long-range links stay
alive. 8-ary/CPM, PSK/QAM/OFDM, CDMA and single-channel >25 kHz are not needed for either
initial design point; 4FSK at 48 kSa/s plus 2-level CPFSK at 24 kSa/s cover the two extremes.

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
