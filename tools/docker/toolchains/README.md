<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
# Toolchain images

Container images with a firmware toolchain plus `make`, `python3` and `git`, enough for `make BOARD=<radio>`. Each
image is built for the host's own architecture, so an Apple silicon Mac runs it natively.

| Image (ghcr.io/radiofoundry/) | Toolchain | Script |
|---|---|---|
| `rfoundry-arm-gcc15` | Arm GNU Toolchain 15.2.rel1, Arm's prebuilt release | `build-arm-gcc.sh` |
| `rfoundry-csky-gcc15` | csky-elf GCC 15.2.0, built by `tools/build-csky-toolchain.sh` (`build-csky-gcc.sh 15.2.0`) | `build-csky-gcc.sh` |
| `rfoundry-gcc15` | Both of the above in one image, for every board: the C-SKY tree as built, the Arm tree trimmed to C, LTO and the Cortex-M4, M7 and M33 hard-float multilibs, plus what `rfoundry` needs to flash (below) | `build-gcc.sh` |
| `rfoundry-arm-ci` | The Arm toolchain CI pins, as `tools/install-arm-toolchain.sh` installs it (x86_64 only, no shell): CI copies it out instead of downloading Arm's archive | `build-arm-ci.sh` |

Tags: `<version>-<yyyymmdd>` and `latest` for amd64; the same with `-arm64` for arm64 (`latest-arm64`).
`rfoundry-gcc15` is the exception: its `latest` and `<yyyymmdd>` hold both architectures, and `-amd64` or `-arm64`
names one. The images CI uses are the ones `platform/<platform>/platform.toml` `[toolchain]` names.

## Engine

The scripts use Apple's `container` on macOS when it's installed, otherwise `docker`; `RFOUNDRY_ENGINE=docker` or
`=container` picks one. Apple's `container` needs macOS 26 and Apple silicon:

```
brew install container
container system start
```

## Building in a container on a Mac

```
tools/docker/toolchains/run.sh ghcr.io/radiofoundry/rfoundry-arm-gcc15:latest-arm64 make BOARD=<radio>
tools/docker/toolchains/run.sh ghcr.io/radiofoundry/rfoundry-csky-gcc15:latest-arm64 make BOARD=<radio>
```

`run.sh` mounts the tree at its own path and pulls the image on first use. The packages are private to the
organization for now: log in first (`gh auth token | container registry login ghcr.io -u <github-user>
--password-stdin`). Apple's `container` gives each container a VM; `run.sh` gives it every CPU and 6 GB of memory
(`RFOUNDRY_MEM`).

### One image for every board

`rfoundry-gcc15` builds both platforms' boards, so one image covers the whole tree:

```
tools/docker/toolchains/run.sh ghcr.io/radiofoundry/rfoundry-gcc15:latest make BOARD=<radio>
```

`latest` holds the amd64 and arm64 images, so each host pulls its own. The image holds what `make BOARD=<radio>` runs
(`make`, `python3`, `git` and the two cross toolchains) and what `tools/rfoundry` needs to flash (pyusb, pyserial,
libusb and CA certificates, about 4 MB). The host tests (`make -C tests/host`), the site and the rest of `tools/ci.sh`
run on the host. `build-gcc.sh` makes it from the two toolchain images without rebuilding either. It keeps only the Arm
multilibs in its `MULTILIBS` list, so a board on another Arm core needs that core's directory added there first.

Flashing from the image needs a Linux host, which can pass the radio's USB and serial devices in. Apple's `container`
and Docker Desktop on a Mac run each container in a VM without USB or serial devices, so on a Mac flash with
`rfoundry` installed natively ([tools/rfoundry](../../rfoundry/README.md)) or the web installer. On Linux, set up the
host as for a native `rfoundry` (the udev rule and the `dialout` group, [tools/rfoundry](../../rfoundry/README.md)),
then run it as yourself:

```
mkdir -p ~/.config/rfoundry
docker run --rm -it --user "$(id -u):$(id -g)" $(id -G | sed 's/[0-9][0-9]*/--group-add &/g') \
	-v /dev:/dev --device-cgroup-rule='c 166:* rmw' --device-cgroup-rule='c 188:* rmw' \
	--device-cgroup-rule='c 189:* rmw' -e HOME="$HOME" -v "$HOME/.config/rfoundry:$HOME/.config/rfoundry" \
	-v "$PWD:$PWD" -w "$PWD" -e PYTHONPATH="$PWD/tools/rfoundry" ghcr.io/radiofoundry/rfoundry-gcc15:latest \
	python3 -m rfoundry flash build/<radio>/rfoundry_<radio>.bin --board <radio>
```

- `/dev` and the three device rules (USB serial ports 166 and 188, USB devices 189): the radio's serial port and its
  bootloader stay reachable after the radio restarts into the bootloader and comes back.
- `~/.config/rfoundry`: the codecs, boot keys and radio details rfoundry saves outlive the container and are the same
  as a native `rfoundry`'s, so an installation that stopped halfway can resume from either.

### The C-SKY compiler CI uses, natively

CI's csky-elf image (`platform/hrc7000/platform.toml` `[toolchain] image`) is x86_64 only, so on Apple silicon
`tools/docker/csky-toolchain/run.sh` runs it emulated. `build-csky-gcc.sh` with no version builds the GCC that
`[toolchain] version` pins, for the Mac's own architecture. It makes the same code as CI's image, so
`tools/ci.sh` runs as in CI but natively:

```
tools/docker/toolchains/build-csky-gcc.sh                     # rfoundry/csky-gcc<major>:<version>-<date>-arm64
RFOUNDRY_CSKY_IMAGE=rfoundry/csky-gcc<major>:<version>-<date>-arm64 \
	tools/docker/csky-toolchain/run.sh tools/ci.sh --quick --steps firmware --toolchain csky
```

Build it again when `[toolchain] version` changes.

## Making and publishing an image

```
tools/docker/toolchains/build-arm-gcc.sh [VERSION]            # about 3 GB free while it builds
tools/docker/toolchains/build-csky-gcc.sh [GCC_VERSION] [WORK] # about 6 GB free; 15 minutes on 8 cores
tools/docker/toolchains/build-gcc.sh                          # from the two images above; about 1.5 GB free
tools/docker/toolchains/push.sh rfoundry/arm-gcc15:15.2.rel1-<date>-arm64 ghcr.io/radiofoundry/rfoundry-arm-gcc15
```

`push.sh` pushes the image's own tag and `latest` (or `latest-arm64`), or the tags given after the repository. Log in
to the registry first and out afterwards; the scripts never handle a token.

`rfoundry-gcc15` goes up from an x86_64 and an arm64 host, each as `<yyyymmdd>-<arch>` and `latest-<arch>`
(`push.sh rfoundry/gcc15:<date>[-arm64] ghcr.io/radiofoundry/rfoundry-gcc15 <date>-<arch> latest-<arch>`).
`multiarch.sh` then joins the two under `<date>` and under `latest`.

CI's C-SKY image goes up for amd64 and arm64 hosts under one tag. `publish-csky-gcc.sh` builds it on each
architecture, checks with `csky-firmware-sums.sh` that it builds the same firmware as the pinned image, and pushes it
with `push.sh`; `multiarch.sh` then joins the two. The steps, and the `csky-image.yml` workflow that runs them, are in
[docs/dev/ci-runners.md](../../../docs/dev/ci-runners.md#publishing-it-to-github-packages-ghcrio).

On a Mac, `container build` leaves a BuildKit VM running with its cache. Its disk only grows; `container builder
delete --force` frees it.
