<!-- SPDX-License-Identifier: MIT -->

# CI Runners and Images

Where the [CI](ci.md) workflows run: the Gitea runner, the GitHub self-hosted runner, GitHub's hosted runners, the
csky-elf container image and the hardware-in-the-loop runner.

## The Gitea runner

A VM (Ubuntu 24.04) running `gitea-runner` (`act_runner.service`, configuration in
`/etc/gitea_runner.conf`), with the labels `ubuntu-latest`, `ubuntu-24.04` and `ubuntu-22.04` mapped to
`docker.gitea.com/runner-images`. Each job runs in a fresh container of that image, as root; the workspace is a
Docker volume. The runner mounts the host's Docker socket into job containers (`container.docker_host` empty), which
the C-SKY jobs use: `run.sh` starts the csky-elf image with the job container's volumes (`--volumes-from`), so the
image never has to be the job's own container (it has no Node.js for the JavaScript actions) and the runner's
`force_pull: true` never tries to fetch the locally built image from Docker Hub.

Things to know:

- The root disk is small and holds Docker's storage (the job containers, workspaces and the runner's cache). The trimmed
  toolchain and the pruning of build trees (the default in `tools/ci.sh`) keep the jobs small; check `df -h /` before adding jobs. `/scratch` is
  where `build.sh` builds the toolchain.
- The VM's virtual CPU lacks x86-64-v2, which current NumPy wheels from PyPI require (they stop with "NumPy was built
  with baseline optimizations (X86_V2)"). The workflows install NumPy from Ubuntu's packages instead, which works;
  a Proxmox CPU type of `x86-64-v2-AES` or `host` would remove the limit.
- Gitea runs `schedule`, `workflow_dispatch` (with inputs), path filters, `vars`, `concurrency` (older Gitea
  versions ignore it, so superseded runs then finish instead of being canceled), the cache
  (`actions/cache@v4` on the runner's built-in cache server) and `actions/upload-artifact@v4`. The job summary
  (`$GITHUB_STEP_SUMMARY`) is written but not shown by Gitea; the size and coverage tables are also in the logs.

## GitHub hosted runners

On GitHub every workflow runs on GitHub's hosted runners (`ubuntu-24.04`, and for `release.yml`'s rfoundry builds
`ubuntu-22.04`, macOS and Windows), except `hil.yml` ([below](#hil-runner)). The repository is public, so they cost
nothing. Each job starts on a fresh VM: it installs what it needs (`apt-get`, the pinned Arm toolchain) and pulls the
public csky-elf image for the C-SKY builds. On a private copy they use the account's Actions minutes, so `ci.yml` and
`nightly.yml` run there only when `RFOUNDRY_CI_GITHUB` is `true`.

A fork's `pull_request` runs wait for a maintainer's approval (Settings, Actions, "Approval for running fork pull
request workflows": all external contributors). Approve a run only after reading its changes to `.github/` and to the
scripts the jobs run.

## The GitHub self-hosted runner

Retired: no workflow routes a job to it any more, and the repository variable `RFOUNDRY_CI_RUNNER` is unused. The
image and its job gate stay in `tools/ci-runner/` (its README has the setup).

### Which jobs it takes

None. A self-hosted runner on a public repository runs any `pull_request` job that names its label, from a fork's
own copy of a workflow, so bringing one back takes `tools/ci-runner/job-gate.sh` (it refuses every workflow that isn't
`main`'s or a `v*` tag's) and never a job that runs a pull request's code.

## The csky-elf image

The C-SKY jobs use the image `platform/hrc7000/platform.toml` `[toolchain] image` names,
`ghcr.io/radiofoundry/rfoundry-csky-gcc<major>:<tag>@sha256:<digest>`, a public package: anyone can pull it, with no
login. The tag is multi-platform: an amd64 host (the CI runners) pulls the amd64 image, an arm64 host (an Apple silicon
Mac) the arm64 one, so neither runs the other's under emulation. The repository variable `RFOUNDRY_CSKY_IMAGE`
overrides it in `ci.yml`, `nightly.yml` and `release.yml` (`pr-tests.yml` reads no variable); leave it unset to
follow the pin. The scripts that build
and publish it are in `tools/docker/toolchains/` ([README](../../tools/docker/toolchains/README.md)):
`build-csky-gcc.sh` builds the image for `[toolchain] version` (`rfoundry/csky-gcc<major>:<version>-<date>`, with
`-arm64` on an arm64 host) and `publish-csky-gcc.sh` checks and publishes it (below).
`tools/docker/csky-toolchain/run.sh` uses an image already on the Docker host, and pulls one only when the name starts
with a registry host (`ghcr.io/...`, `docker.io/...`), never a bare name from Docker Hub. When the image can't be had,
a CI or nightly job ends with a notice instead of failing; the release job fails.

### Publishing it to GitHub Packages (ghcr.io)

Publish a new image only when the toolchain changes (`[toolchain] version`, `tools/build-csky-toolchain.sh`, the
Dockerfiles): the pin carries the digest, so nothing reads a rebuilt image until the pin names it. Each architecture
is built on a host of its own (natively the build takes under an hour; under emulation many hours), checked, pushed,
and then the two are joined under one tag. The scripts are in `tools/docker/toolchains/`. TAG defaults to
`<[toolchain] version>-<yyyymmdd>`, as the Arm images are tagged:

| Step | Script | Does |
|---|---|---|
| 1, on an x86_64 host | `publish-csky-gcc.sh [--no-check] REPO [TAG]` | `build-csky-gcc.sh`, then `csky-firmware-sums.sh` in the new image and in the pinned one: every csky board's `.bin` files must be the same byte for byte. Pushes `REPO:TAG-amd64` with `push.sh` |
| 2, on an arm64 host | the same | the same, `REPO:TAG-arm64` |
| 3, anywhere | `multiarch.sh REPO:TAG REPO:TAG-amd64 REPO:TAG-arm64` | one multi-platform tag; prints `REPO:TAG@sha256:<digest>` to pin |

`publish-csky-gcc.sh` refuses a `REPO:TAG-<arch>` that is already in the registry. `--no-check` skips comparing with
the pinned image and prints the new image's sums instead, for a compiler bump (`[toolchain] version`), when the sums
change: run the first host with `--no-check`, put those sums in the pin pull request, and pass them as `EXPECT=<file>`
on the second host so the two architectures are still checked against each other. `SRC=<local image>` publishes an
image already built instead of building one; `EXPECT=<file>` takes the expected sums from `csky-firmware-sums.sh`
output (same commit) instead of building with the pinned image, which on the other architecture runs under emulation.
`multiarch.sh` refuses a source that is more than one platform or two sources of the same one. The digest it prints is
the index's, so it pins both images; each host pulls exactly the manifest its source tag named. A new pin therefore
gives the CI runners a new amd64 image too: the firmware check in `publish-csky-gcc.sh` is what keeps their output the
same.

**On GitHub**, the `csky-image.yml` workflow runs the three steps within one compiler version (Actions, C-SKY image,
Run workflow, on `main`; the package is `rfoundry-csky-gcc<major>` from `[toolchain] version`, and the tag defaults to
`<version>-<yyyymmdd>` with the day's date): one job sums the pinned image's firmware, `publish-csky-gcc.sh` runs on
`ubuntu-24.04` and `ubuntu-24.04-arm` with `EXPECT` set to those sums, and `multiarch.sh` joins them. The run's summary
has the line to pin. It pushes with the job's own token, so the package needs the repository once in its "Manage
Actions access" with the **Write** role (a package a person pushed first doesn't list it).

**By hand**, log Docker in with a token through stdin (it never appears in a command line, a file in the repository or
a log), run the steps, and log out again:

```
gh auth refresh -h github.com -s write:packages
gh auth token | docker login ghcr.io -u <github-user> --password-stdin
tools/docker/toolchains/publish-csky-gcc.sh ghcr.io/<owner>/rfoundry-csky-gcc<major> <tag>   # on each architecture
tools/docker/toolchains/multiarch.sh ghcr.io/<owner>/rfoundry-csky-gcc<major>:<tag> \
	ghcr.io/<owner>/rfoundry-csky-gcc<major>:<tag>-amd64 ghcr.io/<owner>/rfoundry-csky-gcc<major>:<tag>-arm64
docker logout ghcr.io
gh auth refresh -h github.com -r write:packages          # optional: drop the scope again
```

None of the scripts handles a credential: log in before and out after. `tools/docker/toolchains/push.sh SRC REPO`
pushes any other local image the same way, to ghcr.io or to Docker Hub (`docker.io/<user>/...` after `docker login`).

A new package on ghcr.io is **private**: make it public (the package's settings, "Change visibility"), then set
`[toolchain] image` in `platform/hrc7000/platform.toml` to what `multiarch.sh` printed, the tag and its digest (a fixed
tag and digest keep CI reproducible). A private copy of the repository can keep a private image instead: set
`RFOUNDRY_CSKY_IMAGE` to it and `RFOUNDRY_CSKY_REGISTRY=ghcr.io`, and give the package's "Manage Actions access" the
repository with read access; `ci.yml`, `nightly.yml` and `release.yml` then log in with the job's own token
(`packages: read`). On the Gitea runner, pull a private image once on the VM, or set the secret
`RFOUNDRY_CSKY_REGISTRY_TOKEN` (a classic token with only `read:packages`) and the variable `RFOUNDRY_CSKY_REGISTRY_USER`.

## HIL runner

`hil.yml` runs the hardware-in-the-loop suite (`tests/hil/README.md`) on a self-hosted runner labeled `rfoundry-hil`,
which has to be the machine with the radio on USB and network access to the bench board. To set
one up on the bench Mac:

- **Gitea** (the primary): download `gitea-runner` (act_runner) for macOS arm64, then
  `gitea-runner register --instance https://<gitea-host> --token <registration token from the
  repository's Settings, Actions, Runners> --name bench-mac --labels rfoundry-hil:host` and run
  `gitea-runner daemon` (a LaunchAgent keeps it up). The `:host` label runs jobs directly on the Mac, not in Docker,
  so the job sees the USB serial ports; the JavaScript actions need `node` on the PATH (`brew install node`).
- **GitHub**: only on a private copy of the repository: Settings, Actions, Runners, New self-hosted runner, macOS
  ARM64; run `./config.sh` with the label `rfoundry-hil`, then `./svc.sh install` and `./svc.sh start`. Never on the
  public repository: a pull request's own workflow could name the label and run on the machine with the radio and the
  bench ([above](#the-github-self-hosted-runner)).

The runner's environment (the LaunchAgent's, or a `.env` file next to `gitea-runner`; never the repository) provides:

| Variable | What |
|---|---|
| `RFOUNDRY_BENCH_API` | the bench board, `HOST[:PORT]` |
| `RFOUNDRY_PORT` | the radio's serial port when several are present |
| `RFOUNDRY_HIL_AMBE` | optional: other AMBE+2 speech for the voice tests, in place of `tests/data/voice` (outside the repository) |
| `RFOUNDRY_RADIO_LOCK` | the lock file everyone at the bench takes before using the radio (default `~/.rfoundry-radio.lock`); the job holds it with `lockf` for the whole run. `tools/bringup.py run` takes the same file, with `{port}` in it replaced by the radio's port; without the variable it locks `~/.rfoundry-radio-<port>.lock`, so a bench with two radios runs a bring-up on each |

Run it from Actions, HIL, Run workflow, with the inputs that map to the pytest flags: `rf` (`--allow-rf
--allow-service-stop`), `usb_switch`, `codeplug_write`, `reboot`, a `-k` selection and extra options. Without any
it runs the radio-only tests, which never transmit. A full run with RF takes 30 to 40 minutes. The JUnit XML and
the screenshots are the `hil-results` artifact. A scheduled nightly run happens only when the repository variable
`RFOUNDRY_HIL_SCHEDULE` is `true`, with the flags in `RFOUNDRY_HIL_SCHEDULE_FLAGS`.

Gotchas:

- **The radio's firmware isn't flashed by the workflow.** Putting the radio in its bootloader takes a person
  (`tools/rfoundry`); the job tests whatever is on the radio and prints its version first. Flash the commit to test
  before starting the run.
- **USB personality tests can strand the radio.** `usb_switch` tests switch the radio to a CDC-NCM network adapter
  and back. When macOS misses the NCM carrier the radio can stay a network adapter, and only a power cycle brings the
  serial port back; later tests then skip with "no radio". Leave `usb_switch` off for unattended runs.
- **Transmitting stays on the approved test frequencies.** The RF tests use the defaults in `tests/hil/conftest.py`
  (DMR, FM and APRS AFSK at the lowest power; APRS sends the operator's call). Never pass
  other frequencies in the `extra` input, and run `rf` only with the dummy load or antenna of the bench set-up.
- **One radio, one run.** The workflow's concurrency group keeps HIL runs one at a time and never cancels a running
  one (it might be transmitting or restoring a codeplug); the lock keeps people and agents off the radio meanwhile.
- If the runner is offline a manual run waits in the queue (Gitea) or fails after a day (GitHub).
