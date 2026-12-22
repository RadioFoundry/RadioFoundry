<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# P25 AES-256

AES-256 voice encryption on P25 conventional channels, as TIA-102.AAAD-B defines it (algorithm ID 0x84), with
`CONFIG_P25_AES`. This page describes what the firmware does in its own words. The standard itself is not in the
repository.

## 1. Status

| Part | State |
|---|---|
| Keystream, Phase 1 and Phase 2 (2) | `core/p25/p25_aes.c`, checked against the standard's worked AES examples for FDMA and TDMA and its MI table (`tests/host/p25AesTest.c`) |
| Phase 1 calls sent and heard (3) | `core/p25/p25_call.c` and `p25_engine.c`; host tested end to end, late entry included (`p25Test`, `radioCoreTestP25Nxdn`) |
| Encrypted IDs (3.2) | per channel; host tested |
| Keys, the first MI (4) | traffic keys of a P25 system (type 2); each call's first MI a seed of the radio-wide IV reservation, shared with NXDN AES |
| On the radio (5) | P25 AES as a mode in the channel editor and the VFO; refusal reasons on PTT |
| On air | checked between two RadioFoundry radios of different makes and with a commercial radio, both ways, late entry and a key ID mismatch included. Encrypted IDs: checked on transmit with a commercial radio and on receive between RadioFoundry radios; not yet on receive from a commercial radio |
| Not covered | trunked channels (kind 3) and Phase 2 voice channels: an encrypted call there is held, not decrypted. DES, ADP and other algorithms: no keys, PTT refused on a channel set to one |

## 2. Keystream

| Part | Layout |
|---|---|
| Key | 256 bits, picked by the call's 16-bit key ID (KID) in the channel's system |
| Superframe | Phase 1: an LDU1 and the LDU2 after it (360 ms). Each superframe has its own 64-bit message indicator (MI) |
| MI sequence | the 64-bit LFSR NXDN AES uses ([nxdn.md](nxdn.md) 5.1, `core/crypto/aes_iv64.c`); 64 shifts give the next superframe's MI |
| AES input | 128 bits: the superframe's MI, then the next MI |
| Keystream | AES-256 in OFB mode from that input. The first output block is discarded; the next 15 blocks give 213 octets (Phase 2: 126) |

The octets go onto the superframe's plain text in a fixed order (`p25_aes_voice_octet`, `p25_aes_lsd_octet`):

| Keystream octets | Phase 1 plain text |
|---|---|
| 0-2 | unused |
| 3-10 | LDU1 link control, its last 8 octets (3.2) |
| 11 + 11n, n 0-7 | LDU1 IMBE frames 1-8, 11 octets each |
| 99-100 | LDU1 low speed data |
| 101-111 | LDU1 IMBE frame 9 |
| 112 + 11n, n 0-7 | LDU2 IMBE frames 10-17 |
| 200-201 | LDU2 low speed data |
| 202-212 | LDU2 IMBE frame 18 |

IMBE frames are encrypted as their 88 parameter bits, before FEC on transmit and after FEC on receive. Phase 2 uses
the first 126 octets, 7 for each of the superframe's 18 AMBE frames (49 bits, the 7th octet's low 7 bits unused).

## 3. On air (Phase 1)

| Where | Sent |
|---|---|
| Header (HDU) | the first superframe's MI, ALGID 0x84, the KID. The talk group stays in the clear |
| LDU1 | link control (3.2), voice and low speed data encrypted with the superframe's keystream |
| LDU2 encryption sync | the next superframe's MI, ALGID, KID; voice and low speed data encrypted |

**Transmit.** The engine asks for the key of the channel's key system and KID, and for the first MI (4). Without
either it refuses PTT and sends nothing: a call is never sent in the clear on a P25 AES channel. Each LDU1 builds its
superframe's keystream; each LDU2 puts the next MI in its encryption sync. The key schedule and keystream are wiped
when the call ends.

**Receive.** Only a channel in P25 AES decrypts (5). The key is the one of the call's KID in the channel's key system.

| Joins at | Plays from |
|---|---|
| The header | the first voice frame: the header's MI is the first superframe's |
| An LDU2 | that LDU2's voice: its MI is the next superframe's, and one step back gives the current one (`p25_aes_mi_prev`) |
| An LDU1 | the next LDU2: until then the algorithm isn't known, so the LDU1 is held, not played as noise |

A call whose key the radio doesn't hold is tracked (caller, talk group, encrypted) but not played.

### 3.2 Encrypted IDs

A P25 AES channel can also encrypt its link control: the talk group or unit called and the caller's unit ID. Bit 7 of
the link control format (LCF) marks it, and its last 8 octets are encrypted with keystream octets 3-10 of the
superframe. It is set per channel (5, [p25-codeplug.md](p25-codeplug.md) 2.4); the VFO and plain channels send the
IDs in the clear. The header's talk group is not covered and stays readable.

On receive, protected link control is decrypted whenever the key is held, and the call shows the caller as usual.
Without the key the call's IDs stay unread; the call layer still marks it (`p25_call_t.lc_protected`).

## 4. Keys and the first MI

Keys are traffic keys (`codeplug_traffic_key`) of a system of type 2, algorithm 0x84, 32 octets, with a 16-bit key ID
([p25-codeplug.md](p25-codeplug.md) 2.4). They are entered in the Codeplug Editor or loaded over USB
(`rfoundry_debug.py p25 key load ID`).

The engine's hooks (`p25_engine_hooks_t`):

| Hook | Gives |
|---|---|
| `aes_key(system, kid, key)` | the key, from the codeplug (`p25_system_aes_key`) |
| `aes_tx_mi()` | the call's first MI, the next seed of the radio's IV reservation (`core/radio/radio_aes_iv.c`); 0: none ready, PTT refused |

The engine's two key schedules, receive and transmit (480 octets), are in memory the caller gives
(`p25_engine_cfg_t.keys`). The radio core gives the trunking follower's, which a conventional channel doesn't use, so
P25 AES adds nothing to the memory P25 runs in, which on some platforms is the DMR vocoder's, lent while P25 runs. Both
are wiped when a call or the channel ends.

The standard leaves the choice of a call's first MI to the radio, as long as no MI is used twice with a key. The radio
takes it from the IV reservation that NXDN AES also uses ([nxdn.md](nxdn.md) 5.1.1, `radio_aes_iv.c`):

| Part | What |
|---|---|
| Reservation | 8 calls of 1024 LFSR steps each (`AES_IV64_RESERVATION_STEPS`). Its end is saved in the settings (`aes_iv_seed_hi`, `aes_iv_seed_lo`, [settings-store.md](settings-store.md)) before any of its seeds is used, so a restart never reuses one |
| A call | takes the next reserved seed as its first MI. Each superframe steps the LFSR once, so the call's MIs stay inside its 1024 steps |
| A long call | ends by itself with a terminator after 1024 superframes (about 6 minutes), so it never sends an MI reserved for the next call |
| First power-up | the first seed is an AES block of the chip's unique ID, a tag and the uptime, encrypted with the transmit key |

The radio reserves and saves seeds between transmissions while a channel or the VFO is set to transmit P25 AES or NXDN
AES, and refuses AES PTT until the save is done (5). An MI of 0 is never sent.

## 5. On the radio

P25 AES is a mode of its own, offered where P25 is and the radio holds a P25 AES key.

| Where | How |
|---|---|
| A stored channel | the channel editor's Mode row: FM, DMR, P25, P25 AES, NXDN, NXDN AES, YSF in turn. It starts with the lowest key (by system, then KID) and the IDs encrypted. The AES key row shows the system's number and the KID as 4 hex digits ("3/1234"), as keyloaders show it, and OK steps to the next key. The **Encrypt IDs** row (On / Off) sets 3.2. P25 and P25 AES in turn keep the NACs and the squelch |
| VFO, a plain channel | the mode tile after P25, `radio_req_mode(RADIO_MODE_P25 \| RADIO_MODE_AES)`. `channel_t.aes_ref` nonzero; the VFO's is saved in `cp_flags` ([settings-store.md](settings-store.md)). It transmits with the lowest key, IDs in the clear |
| Save to channel | a P25 AES VFO or plain channel becomes a stored P25 AES channel with the lowest key, IDs in the clear |
| Shown | "P25 AES" on the Mode row and in the tile's message; "P-AES" on the status strip and the home info line (`radio_p25_view_t.tx_aes`) |

PTT on a P25 AES channel that can't encrypt is refused with the reason DMR AES shows
(`radio_air_ops_t.aes_deny`): "AES key or TX disabled" (`TXDENY_AES_KEY`) when the key is missing, and "AES: saving,
try again" (`TXDENY_AES_WAIT`) while the IV reservation is being saved (4).

A stored channel with an algorithm other than 0x84 is still P25 AES to the radio in that it never transmits in the
clear: it has no key of that algorithm, so PTT is refused.

## 6. Tests

| Test | Checks |
|---|---|
| `p25AesTest` | the MI LFSR table, the FDMA and TDMA keystreams and ciphertext of the standard's examples, the low speed data octets |
| `p25Test` | an encrypted call over the simulated air: on-air fields equal the plain text XOR the keystream; a receiver with the key hears every frame and the IDs; one without hears nothing; late entry at an LDU2 and an LDU1; IDs left clear when the option is off; a held AES call ends after 1024 superframes, a clear one goes on |
| `radioCoreTestP25Nxdn` | the refusal reasons; each call's first MI the next reserved seed; a call sent with and without encrypted IDs, heard by a far radio with and without the key; a far AES call played; the VFO's P25 AES |
| `p25CodeplugTest` | the block's encryption fields, a save that clears them, the key lookups |
| `uiFlowTest` | the Mode row, the AES key and Encrypt IDs rows, a saved channel reopened, the VFO's mode tile |
| `site/tests/modes.test.mjs` | the Codeplug Editor's keys, transmit key and Encrypt IDs, and keys or algorithms it can't read kept as stored |
