# Disclaimer and legal notice

RadioFoundry is an independent, non-commercial open-source project. It is **not affiliated with,
endorsed by, or supported by** Radtel, iRadio, Horketech, Artery Technology, Beken, or any other
radio, silicon or software vendor. Product names and trademarks belong to their owners and are
used only to identify the hardware being documented.

## No warranty

The software and documentation are provided "as is", without warranty of any kind, express or
implied, including but not limited to the warranties of merchantability, fitness for a particular
purpose and non-infringement. In no event shall the authors be liable for any claim, damage or
other liability arising from the use of the software or documentation.

## Flashing is at your own risk

Writing firmware to a radio can render it temporarily or permanently unusable. Power loss,
cable faults, wrong images and interrupted transfers can leave a device in a non-booting state.
Before flashing anything:

- read the recovery procedure for your model and make sure it is available to you;
- keep a known-good image and any calibration data backed up;
- never disconnect power or the programming cable during a write.

## Regulatory and legal

Radio transmitters may only be operated with the appropriate licence and on frequencies you are
authorised to use. Encryption features may be regulated in your jurisdiction; you are responsible
for complying with local law. Do not use this project to intercept communications you are not
authorised to receive, to bypass lawful restrictions, or to operate equipment outside its type
approval.

## What is, and is not, in this repository

- **Included:** original source code, written for this project, plus factual documentation of
  hardware behaviour (register values, protocol bytes, pin assignments, timing).
- **Not included:** vendor firmware images, vendor applications, decompiled or disassembled vendor
  code, calibration data, or any material that is not ours to redistribute.

## Clean-room method

Hardware facts in this project were established by observing the device and by static analysis of
publicly available vendor firmware and vendor tools, then recorded as neutral facts in
`docs/` (command bytes, register values, pin maps, timing, memory layout).

The implementation was written independently from those notes. No decompiled or disassembled
vendor code is copied, translated or paraphrased into this repository, and no vendor binary is
redistributed. Where a fact could only be obtained by analysis, the note records the fact and how
it was measured, not the vendor's code.

If you are a rights holder and believe something here is incorrect, contact the maintainers and we
will address it promptly.
