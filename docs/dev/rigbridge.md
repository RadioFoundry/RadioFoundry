<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# RigBridge

RigBridge is a Python service that serves the RadioFoundry web control page to browsers and carries browser
microphone audio to a radio over the USB network link. It runs outside the firmware and does not alter host services
or network configuration.

See the [quick start and troubleshooting guide](../../tools/rigbridge/README.md) for installation,
browser permissions and a first transmission.

## Architecture

The service has three paths to the radio and browser:

| Path | Direction | Protocol | Purpose |
|---|---|---|---|
| Web control | Browser to RigBridge to radio | HTTPS/WSS, then HTTP/WebSocket | Existing page, status, screen, keys, channel selection and receive audio |
| Microphone | Browser to RigBridge to radio | WSS, then USRP UDP | Live 8 kHz mono PCM while PTT is held |
| Receive audio | Radio to RigBridge to browser | Web-control WebSocket, then WSS | Listen playback, raw PCM level meter before browser gain, and playback volume control |

RigBridge is the only web-control WebSocket client on the USB link. The radio accepts one `/ws` client at a time.
RigBridge forwards the radio's text and binary frames to browser clients and forwards authorized browser commands back
to the radio. A browser never connects directly to the radio.

The existing page is served through RigBridge so its radio-specific key map and drawings continue to come from the
radio. Its WebSocket URL must follow the page scheme so HTTPS uses WSS. The browser opens three WebSockets
to RigBridge. The `/ws` connection carries the radio interface, `/ptt` carries press and release commands,
and `/audio` carries binary microphone frames. RigBridge filters the original radio PTT key command.
RigBridge injects its web app manifest and serves the manifest icons itself. No service worker caches live radio
data or commands, so an installed app still needs a reachable RigBridge service and radio.

## Audio and PTT

The browser requests microphone access only after a user starts PTT. An AudioWorklet converts input to 8 kHz mono,
signed 16-bit little-endian PCM and sends one 160-sample frame every 20 ms. RigBridge sends USRP frames to UDP port
34001 from its configured local UDP port, 32001 by default.

After microphone setup, the browser sends `1` once on `/ptt`. RigBridge forwards each accepted 320-byte
audio frame as a keyed USRP packet. It accepts audio only from the current controller while PTT is active.
The browser skips frames when more than 640 bytes are waiting to be sent. It does not replay skipped frames.

While keyed, the browser PTT button displays elapsed transmission time as `mm:ss`. The timer begins when the
browser sends the PTT-on command and resets when PTT ends.

Releasing PTT sends `0` and stops capture. Touch cancellation, loss of pointer capture, window focus loss,
page hiding and microphone track termination also stop capture. RigBridge sends an unkey packet when it
receives the release or detects a disconnect. The watchdog checks every 50 ms and unkeys after more than
350 ms without a valid audio frame. A repeated `1` on the same socket cannot restart a stopped transmission
until the browser sends `0`. The radio's own watchdog covers loss of the UDP link.

**Audio path ready** means the browser has control and both microphone WebSockets are open. UDP has no
handshake. The `/healthz` field `audio_udp` reports `reply_seen` for five seconds after a valid USRP reply
and `inferred` otherwise. Neither value confirms delivery of a particular frame. The `controller` and `ptt`
fields describe the requesting browser session. Both are false for a request without a session token.

## Browser and security

Microphone capture requires a secure browser context. Use direct TLS or terminate TLS at a trusted reverse proxy.
For `tls_mode = "proxy"`, preserve the external Host header and forward WebSocket upgrades for all three
paths. For `auth_mode = "proxy"`, list the immediate proxy addresses in `trusted_proxy_ips`. The proxy must
replace any incoming `X-Forwarded-User` header with the authenticated username. RigBridge checks the
connecting IP and requires a nonempty username. Cross-origin requests to radio `/api/` routes are refused.
For direct TLS with a self-signed certificate, including DNS and IP subject alternative names and client trust setup,
see the [certificate instructions](../../tools/rigbridge/README.md#direct-https-with-a-self-signed-certificate).
Local authentication is suitable for direct RigBridge access. An unauthenticated service bound to a non-loopback
address must display a prominent startup warning.

Audio is never written to disk or included in logs. Microphone gain and playback volume are stored in browser cookies
for the RigBridge origin. Playback volume controls a Web Audio `GainNode`.

PTT is foreground-only on iOS. Browser events release PTT on touch cancellation, page hiding and socket closure;
the service also releases it on connection loss. Background recording and background PTT are unsupported.

## Configuration and operation

Use a TOML file for persistent settings and command-line options for overrides. `--help`, `--version` and
`--check-config` are available without starting network listeners. Keep the web bind address separate from the local
UDP bind address: on a Pi, the first is usually a LAN address and the second is the USB-network address assigned by
the radio link.

The service can start without the radio. RigBridge retries the radio WebSocket and the browser separately
retries each microphone WebSocket. Retry delays start at one second and double up to 30 seconds. When the
radio sends a new hello, RigBridge restores active screen and Listen subscriptions. A running QSO does not
disable the browser PTT button. The radio still determines whether it can transmit.
The optional `rigctld` relay has no browser authentication or TLS. It is disabled until
`rigctld_target_host` is set and defaults to listening on `127.0.0.1:4532`.

For local development, bind to `127.0.0.1`; localhost is a secure context for browser microphone access. For LAN
access, configure TLS and local authentication or a trusted reverse proxy. On Linux, RigBridge can use its own
systemd unit and journald output without installing or modifying other services or network settings.

The [sample systemd unit](../../tools/rigbridge/systemd/rigbridge.service) expects `/usr/bin/rigbridge` and
`/etc/rigbridge/config.toml`. Adjust `ExecStart` to match the installation. The unit uses `DynamicUser=yes`
and `ProtectHome=true`, so install outside home directories and ensure the service can read its configuration.
For local authentication, provision the password and enable the sample `LoadCredential` line. Inspect service
messages with `journalctl -u rigbridge.service -f`.

## Multi-browser control

The first browser control connection owns the controls and PTT. Other browsers can listen and view the display.
When the controller disconnects, RigBridge unkeys before handing control to the next connected browser.
A new controller must press PTT to transmit.

## Verification

The [Python tests](../../tests/host/rigbridgeTest.py) cover configuration, local authentication,
USRP framing, control ownership, WebSocket forwarding, the audio watchdog and repeated presses after a
forced stop. They use simulated endpoints and do not exercise browser microphone permissions.

Browser microphone transmission has been verified in Safari and a Chromium-based browser on macOS. Repeat the
following checks after changes to the browser or radio connection code.

1. Verify receive audio with **Listen**. Change gain and volume, reload, and check both settings.
2. Hold PTT, verify the radio transmit indicator, and release outside the button. Confirm that transmission ends.
3. Interrupt the radio link during PTT. Restore it while still holding the button and verify that the radio
   stays unkeyed until a fresh press. Repeat with the browser connection.
4. Open a second tab, confirm read-only access, then close the first tab and verify control transfers.

A manual compatibility check on a Raspberry Pi 4 with Python 3.13, a 32-bit armhf userspace and a 64-bit kernel
covered browser control, Listen and microphone transmission. Automatic systemd installation and startup remain
unverified. iOS Safari PTT and a deployed TLS reverse proxy also remain unverified. On touch devices, test gesture
cancellation, app switching and screen locking.
