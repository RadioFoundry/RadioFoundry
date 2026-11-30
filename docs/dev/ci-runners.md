<!-- SPDX-License-Identifier: MIT -->

# CI Runners and Images

Where the [CI](ci.md) workflows run: the Gitea runner, GitHub's hosted runners and the csky-elf container image.

GitHub Actions never runs on lab hardware or on self-hosted machines. The hardware-in-the-loop tests run on the
bench, started by people under the bench locks ([tests/hil/README.md](../../tests/hil/README.md)); scheduled lab
runs, when a site has them, are run locally.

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
`ubuntu-22.04`, macOS and Windows). The repository is public, so they cost
nothing. Each job starts on a fresh VM: it installs what it needs (`apt-get`, the pinned Arm toolchain) and pulls the
public csky-elf image for the C-SKY builds. On a private copy they use the account's Actions minutes, so `ci.yml` and
`nightly.yml` run there only when `RFOUNDRY_CI_GITHUB` is `true`.

A fork's `pull_request` runs wait for a maintainer's approval (Settings, Actions, "Approval for running fork pull
request workflows": all external contributors). Approve a run only after reading its changes to `.github/` and to the
scripts the jobs run.

## The GitHub self-hosted runner

Retired, and not to be brought back: no workflow routes a job to the runner, GitHub Actions doesn't run on self-hosted
machines, and the repository variable `RFOUNDRY_CI_RUNNER` is unused. `tools/ci-runner/` (the image and its job gate)
is kept for reference only.

## The csky-elf image

The C-SKY jobs use the image `platform/hrc7000/platform.toml` `[toolchain] image` names,
`ghcr.io/radiofoundry/rfoundry-csky-gcc14:<date>`, a public package: anyone can pull it, with no login. The repository
variable `RFOUNDRY_CSKY_IMAGE` overrides it in `ci.yml`, `nightly.yml` and `release.yml` (`pr-tests.yml` reads no
variable). `tools/docker/csky-toolchain/build.sh` builds the image (local tag `rfoundry/csky-gcc14:<date>` and
`:latest`; `<date>-arm64` and `:latest-arm64` on an arm64 host) and `push.sh` publishes it. `run.sh` uses an image
already on the Docker host, and pulls one only when the name starts with a registry host (`ghcr.io/...`,
`docker.io/...`), never a bare name from Docker Hub. When the image
can't be had, a CI or nightly job ends with a notice instead of failing; the release job fails.

### Publishing it to GitHub Packages (ghcr.io)

The `gh` login on the Mac lacks the `write:packages` scope; add it, log the VM's Docker in with that token through
stdin (it never appears in a command line, a file in the repository or a log), push, and log out again:

```
gh auth refresh -h github.com -s write:packages
gh auth token | ssh <runner-vm> 'docker login ghcr.io -u <github-user> --password-stdin'
ssh <runner-vm> 'cd <a checkout> && tools/docker/csky-toolchain/push.sh ghcr.io/<owner>/rfoundry-csky-gcc14'
ssh <runner-vm> 'docker logout ghcr.io'
gh auth refresh -h github.com -r write:packages          # optional: drop the scope again
```

`push.sh REPO [TAG...]` tags the local image (`SRC`, default `rfoundry/csky-gcc14:latest`) as `REPO:<its dated tag>`
and `REPO:latest` (`REPO:latest-arm64` for an `-arm64` image), pushes both and prints the digest. It never handles a
credential: log in before and out after.
The same script pushes to Docker Hub (`push.sh docker.io/<user>/rfoundry-csky-gcc14` after `docker login`).

A new package on ghcr.io is **private**: make it public (the package's settings, "Change visibility"), then set
`[toolchain] image` in `platform/hrc7000/platform.toml` to the new dated tag (a fixed tag keeps CI reproducible;
`latest` follows each push). A private copy of the repository can keep a private image instead: set
`RFOUNDRY_CSKY_IMAGE` to it and `RFOUNDRY_CSKY_REGISTRY=ghcr.io`, and give the package's "Manage Actions access" the
repository with read access; `ci.yml`, `nightly.yml` and `release.yml` then log in with the job's own token
(`packages: read`). On the Gitea runner, pull a private image once on the VM, or set the secret
`RFOUNDRY_CSKY_REGISTRY_TOKEN` (a classic token with only `read:packages`) and the variable `RFOUNDRY_CSKY_REGISTRY_USER`.
