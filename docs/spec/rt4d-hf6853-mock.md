# RT-4D HF6853 0x68 contract mock

`boards/rt4d/mock/` contains a model-derived host-side mock of the HF6853
baseband 0x68 link for testing the AT32/host logic without the module. It is
**not silicon-confirmed**: each canned response is a contract vector that the
patched firmware/emulator is expected to match and that the bench capture must
promote to a hardware fact.

## What it speaks

- Frame codec: `hf6853_frame.py` (0x68 ... checksum ... 0x10, short/long forms).
- Host commands: `0x25`/`0x1A` answers, generic ACKs including DMR/channel/tune
  commands, `0x05` canned RSSI/noise, `0x62` monitor set + canned monitor report,
  `0x52`/`0x53`/`0x54` recording/playback voice upload/download, `0x81` key
  upload/clear, `0x19` key list, `0x07`/`0x55` SMS/mode, `0x60` in-call GPS,
  `0x61` whitelisted RF register, `0xBE` diagnostic enable.
- Async/poll frames: synthetic 0x54 AMBE uploads while 0x52 is on, 5F5F threshold
  probes and 87-byte 0xBE diagnostic frames (via `hf6853_demod_tap.py`).

## Seam

`MockByteStream` reassembles/fragments raw 0x68 bytes; `hf6853_mock.py` supports
stdio bytes and a pty:

```sh
python3 boards/rt4d/mock/hf6853_mock.py --pty --rssi 0xA6 --noise 0x2B
# prints: HF6853 mock pty: /dev/ttysNNN
```

The same vectors are exercised in CI by `boards/rt4d/mock/test_hf6853_mock.py`
(target `rt4dHf6853MockTest` in `boards/rt4d/tests/host.mk`).

## Status

Model-derived only. Analog RF/discriminator/audio levels, normal-mode AT32↔module
link health and real on-air behavior still require bench capture; every mock
vector stays labeled as a model contract until then.
