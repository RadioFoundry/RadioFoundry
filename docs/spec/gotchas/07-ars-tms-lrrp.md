<!-- SPDX-License-Identifier: MIT -->

# Gotchas 7: ARS, TMS, LRRP, UDT

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**7.1 ARS has no standard destination.** Every system programs its own "ARS Radio ID"; with none set, send nothing.
Registration and deregistration are unconfirmed private IPv4/UDP 4005 at Rate 1/2 with two preambles.

**7.2 Bounded retries.** A commercial portable retries forever, which floods a channel with no server. Retry 30 s, 1, 2, 4, 8 min
(6 tries), then wait for a change.

**7.3 ARS response details.** A response with the ACK/NAK bit (0x40) set is a refusal. The octet after the header is the
refresh time in 30-minute units; 0 means no refresh expected; no octet means the 30-minute default.

**7.4 Power-off deregistration needs time on air.** Hold the power-off screen up to 3 s until the deregistration is on
air (listen before talk can hold it); a supply cut can't do it. Tests: `testArsPowerOff`
(dmrDataServiceTest), `test_power_off_ars` (radioCoreTest).

**7.6 UDT location and LRRP.** UDT NMEA: DPF 0, format 5, opcode 0x1A, one Rate 1/2 block, CRC-CCITT unmasked (an assumption;
other makers' receivers may differ). Positions older than 30 s go out without the fix flag. LRRP
periodic interval 30 s to 1 day, distance checked every interval (30 s default), at most 2 triggers, emergency and one
shot refused (0x0A).
