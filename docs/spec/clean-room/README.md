# Clean-room protocol specifications and provenance

This directory holds the written clean-room specifications used for the RT-4D extended
digital modes (M17, Yaesu System Fusion / YSF, and D-STAR DV). RadioFoundry itself is
MIT-licensed; these documents are part of the MIT tree. The purpose of this directory is
to keep protocol facts, license boundaries, and implementation instructions separate from
any GPL reference tree so that every mode can be implemented, reviewed, and released
without copying third-party code or vendor blobs.

## Source hierarchy

Protocol facts in these specifications come from the following sources, in order:

1. **Primary public standards.** The M17 Project protocol specification, the Yaesu Musen
   *Amateur Radio Digital Standards*, and the JARL *Digitalization Technology Standard
   for Amateur Radio (D-STAR)*. Each mode document lists the exact document, version/date,
   URL, and the sections used.
2. **Independent conformance material and captures.** Public conformance vectors whose
   license permits use, and RadioFoundry-generated host vectors or off-air captures from
   the bench radio. Test-vector origin is recorded with the tests.
3. **Secondary public descriptions.** Public protocol overviews may be used only to
   cross-check primary facts. They are not a source of copied code or wording.

Implementations must be written from the written specification in this directory, not
from GPL firmware source. Any third-party codec or table component is kept as a separately
noticed component with its own license and attribution.

## Lyra DM-32 reference tree boundary

The DM-32/NXDN-P25 "Lyra" firmware repository is **GPL-3.0-or-later**. It is kept outside
this repository as a reference-only tree and is not included in the MIT tree, release
firmware images, or source archives.

During the initial feasibility investigation, parts of the Lyra source and documentation
were read before the clean-room process was formalized. That means this work is not a
formally isolated "zero-contact" clean room. The mitigation is explicit and documented:

- each specification file is authored in a separate session instructed to use only the
  primary public standards and to avoid the Lyra/GPL tree;
- the documents state what was consulted, what was deliberately not consulted, and the
  license/attribution boundary for codec components;
- implementation code is written from these specifications and the public protocol facts
  they cite, not by copying GPL source, identifiers, comments, or tables;
- any later contributor must follow the same rule and must not copy GPL code or vendor
  blobs into the MIT tree.

This disclosure is intentional: it records the actual provenance and keeps the licensing
boundary auditable.

## Component license boundaries

| Component | License / status | Boundary in this tree |
|---|---|---|
| RadioFoundry protocol specs and implementations | MIT | Main firmware tree |
| M17 protocol | Public M17 Project specification | Protocol facts only; clean-room implementation |
| Codec2 (M17 voice) | LGPL-2.1 (verify upstream notice at integration) | Separate module with its own notice; LGPL compliance/source-offer review required for release images |
| YSF / C4FM | Yaesu digital standards (reference document) | Protocol facts only, no Yaesu code |
| YSF AMBE+2 voice | DVSI / module vocoder | No DVSI code or binaries in this repo; preferred path is the HF6853 vocoder tap once bench-validated |
| D-STAR | JARL standard (reference document) | Protocol facts only, no GPL implementation code |
| D-STAR AMBE2400 voice | Candidate open implementation / ISC-attributed mbelib tables | Only after verifying exact license and attribution; separately noticed module, or clean-room implementation |
| HF6853 vendor firmware | Vendor all-rights-reserved | Never redistributed; user-supplied image patched locally by build scripts |
| Lyra DM-32 tree | GPL-3.0-or-later | Outside this repo; reference only; not shipped |

## Mode documents

- [M17 clean-room specification](m17.md)
- [YSF / C4FM clean-room specification](ysf.md)
- [D-STAR DV clean-room specification](dstar.md)

## Resident detector and optional pack boundary

The VFO detector in `boards/rt4d/vfo_detect.c` identifies all supported modes without
loading a mode pack. DMR, P25, and NXDN remain resident. YSF, M17, and D-STAR are
recognised by lightweight signatures on the existing HF6853 calibration stream; a
confirmed extended-mode signature raises a detection event so the UI can offer the
matching Radio profile pack. No pack is swapped during VFO acquisition or an active call.
