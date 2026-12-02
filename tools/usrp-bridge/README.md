<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# USRP bridge for AllStarLink

**Only for serial radios**: radios without USB networking, which reach the computer over the programming cable
(the DM-32UV, for one; `USB_NETWORK` off in [feature-matrix.md](../../docs/feature-matrix.md)). A radio with USB
networking sends plain 16-bit PCM: point the node straight at it (`rxchannel = USRP/<radio address>:34001:32001`) and
skip this package.

**Experimental, an example.** Not yet run on an AllStarLink node: the bridge is checked by its self-test (both
directions over loopback), the package by an install on Debian 12. Expect changes.

Links a serial radio to an AllStarLink 3 node as the node's radio. Runs on the node's own computer (a Raspberry Pi or
any Debian), next to Asterisk. Python 3 and pppd only; nothing to build.

The radio sends USRP voice as IMA ADPCM ([usrp-adpcm.md](../../docs/spec/usrp-adpcm.md) 5): a quarter of PCM's bytes,
so it fits a programming cable at 115200 baud. AllStarLink's USRP channel plays only 16-bit PCM
([usrp-asl3.md](../../docs/spec/usrp-asl3.md)). The bridge converts between them on the node's computer:

```
radio --cable, PPP, ADPCM--> bridge :32001 --localhost, PCM--> node :32101
radio :34001 <--ADPCM-- bridge :34101 <--PCM-- node
```

| File | What it is |
|---|---|
| `usrp_adpcm_bridge.py` | the bridge. `--self-test` checks it without a radio |
| `rfoundry_ppp.sh` | brings up PPP to a radio on its programming cable (`tools/rfoundry_ppp.sh` in the repository, copied into the package) |
| `rfoundry-ppp@.service` | keeps the PPP link up: starts it when the cable is plugged in, again after the radio restarts |
| `usrp-adpcm-bridge.service` | keeps the bridge running, as `asterisk` |
| `usrp-adpcm-bridge.default` | its ports, installed as `/etc/default/usrp-adpcm-bridge` |
| `debian/`, `build-deb.sh` | the package |

## Get it

A Debian package for AllStarLink 3 (Debian 12, Python 3.11; arm64 on a Raspberry Pi, amd64 elsewhere: the package is
`all`). From a checkout of the repository, `make usrp-bridge` writes `build/rfoundry-usrp-bridge_<version>_all.deb`
(needs `dpkg-deb` only). Copy it to the node.

## Install

On the node, as root:

```
apt install ./rfoundry-usrp-bridge_*_all.deb
python3 /usr/lib/rfoundry-usrp-bridge/usrp_adpcm_bridge.py --self-test
systemctl enable --now rfoundry-ppp@ttyUSB0 usrp-adpcm-bridge
```

The bridge runs as `asterisk`, the node's own account. The PPP service runs as root: pppd makes the network interface
and the script adds the routes. The ports are in `/etc/default/usrp-adpcm-bridge`.

`ttyUSB0` is the programming cable's serial port. A radio with USB in network mode needs no PPP: enable the bridge
only.

In the node's section of `/etc/asterisk/rpt.conf`, point its channel at the bridge, then restart Asterisk:

```
rxchannel = USRP/127.0.0.1:34101:32101
```

The node sends to port 34101 and listens on 32101. These are not the radio's ports (34001, 32001), so the bridge can
use those on the same computer.

## Check

| Command | Shows |
|---|---|
| `systemctl status rfoundry-ppp@ttyUSB0` | the link: the radio's address in the log (12.x.x.x) |
| `journalctl -u usrp-adpcm-bridge -f` | `radio at ...` once the radio is heard, keyup from each side, counters every 5 minutes |

A call the radio receives keys the node. A node transmission keys the radio on its current channel; DMR goes to the
channel's contact.

## Remove

`apt purge rfoundry-usrp-bridge` stops both services and removes everything, the ports file included.
