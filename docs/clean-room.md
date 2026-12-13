# Clean-room notes

This page records **how** the hardware facts in this repository were established. It exists so a
reader can judge the provenance of a constant, a frame layout or a register value.

## Method

1. **Observation.** Behaviour measured on the device: pin levels, bus traffic, timing, replies.
2. **Static analysis.** Publicly available vendor firmware and vendor tools were disassembled or
   decompiled to locate constants and control flow.
3. **Fact extraction.** Only neutral facts were written down: command bytes, register values, pin
   mappings, memory layout, timing, frame sizes. Each note records the fact and how it was
   measured.
4. **Independent implementation.** The source in this repository was written from those notes.
   No decompiled or disassembled vendor code was copied, translated or paraphrased, and no vendor
   binary is redistributed.

Where a fact is uncertain, the note says so instead of presenting it as established.

## Warnings

- Flashing firmware can leave a radio temporarily or permanently unusable. Keep a known-good image
  and the recovery procedure available before writing anything, and never interrupt power during a
  write.
- Operating a transmitter requires the appropriate licence; encryption features may be regulated in
  your jurisdiction. You are responsible for complying with local law.
- This project is independent and not affiliated with or endorsed by any vendor. See
  [`DISCLAIMER.md`](../DISCLAIMER.md).
