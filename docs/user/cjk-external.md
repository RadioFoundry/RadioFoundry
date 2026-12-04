# Optional external Chinese glyphs

An experimental opt-in firmware with a compatible flash region can read a matching external font pack. It adds characters
used in channel and zone names while keeping the built-in font. A missing or invalid pack leaves the ordinary
font available. Stock builds and other radios do not enable this option. The firmware never installs the pack
itself; do not write an arbitrary flash image to the radio. See [the specification](../spec/cjk-external.md)
for its current limitations and the proposed allocation. Provisioning is not yet a supported web flasher operation.
