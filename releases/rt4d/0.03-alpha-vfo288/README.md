# RT-4D 0.03 alpha VFO288

VFO288 is the exact controller, external codec banks and HF6853 application installed and tested over K1 on the development RT-4D. The archive includes a guarded K1 migration tool and the two earlier HF6853 patch profiles. See [field test results](FIELD-RESULTS.md).

## K1 package

The included migration is for the verified **VFO286 controller and bank set with HF checksum 6F0B20A1**. It requires the RT-4D resident K1 updater and a macOS serial device. Stock units and other installed images require their own migration. The standard RadioFoundry Web Installer has no qualified VFO288 bundle.

Use Python 3.11 or later. Install the dependencies with `python3 -m pip install -r requirements.txt`. Run `python3 install.py` for a file-only check. The command prints the result without opening a port. Run `python3 k1/passive.py --port /dev/cu.usbserial-EXAMPLE` to check for an idle RT-4D and battery telemetry.

For the supported predecessor, run this command with your K1 path and a new private journal directory.

```sh
python3 install.py --install-vfo288-from-vfo286 \
  --port /dev/cu.usbserial-EXAMPLE --journal ./private-install-journal
```

Use stable power and keep K1 connected through both writes and the final reboot. The tool verifies the predecessor controller, updater, five banks and modem checksum. It backs up the settings, confirms them again before erase, and compares every settings byte after both firmware writes. The journal holds this radio's codeplug and identifiers. Keep it local. If the tool stops during installation, retain the journal and inspect the last verified step before any recovery attempt.

The exact pair and underlying cable operations were verified on the development unit. The portable launcher was checked offline with both image sets and the bundled writer self-tests. It has yet to run as a standalone package on a second radio.

## HF6853 .24 and .32 patches

[The separate patch kit](modem-patches/README.md) contains version-matched source and offline patches for Radtel 1.2.0.24 and 1.2.0.32. It requires original local OEM inputs. These are earlier modem patch profiles for their documented controller targets. **VFO288 uses the supplied, separately verified .24-derived modem application FA3C37A2. The .32 patch has no verified VFO288 pairing.**

The controller patch included here records the change from the VFO286 source baseline to VFO288. Apply it only against that source baseline.
