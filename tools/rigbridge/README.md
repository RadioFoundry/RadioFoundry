<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# RigBridge

RigBridge serves the RadioFoundry radio-control page to a browser and forwards browser microphone audio to the radio
as USRP UDP. The browser connects only to RigBridge. See [the design and operation guide](../../docs/dev/rigbridge.md).

## Install

RigBridge requires Python 3.11 or later and uses the `websockets` package for browser and radio connections.

Run the commands below from the root of the RadioFoundry checkout. To install with `pipx`, run:

```sh
pipx install ./tools/rigbridge
```

For development, create a virtual environment and install the local package:

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -e ./tools/rigbridge
```

## Run locally

Replace `192.0.2.1` with the radio's USB network IP address. Close any browser tab connected directly to the
radio so RigBridge can take control. For transmission, the firmware needs
[audio linking](../../docs/user/15-usb-network.md#linking-audio-allstarlink-and-dvswitch).

Localhost is a secure browser context, so it can test microphone access
without setting up a LAN certificate.

```sh
rigbridge --radio 192.0.2.1 --web-bind-ip 127.0.0.1 --web-port 8765 --tls off --auth off
```

Open `http://127.0.0.1:8765/`. RigBridge retries automatically if the radio is offline.

## Direct HTTPS with a self-signed certificate

RigBridge can terminate TLS itself. The certificate must include every hostname or IP address used in the browser URL.
Replace the example hostname and address below with a DNS name and IP address that clients use to reach the host:

```sh
rb_tls_dir="$HOME/rigbridge-tls"
rb_host="rigbridge.example.net"
rb_ip="192.0.2.10"
umask 077
mkdir -p "$rb_tls_dir"
openssl req -x509 -newkey rsa:3072 -sha256 -nodes -days 825 \
  -keyout "$rb_tls_dir/rigbridge.key" \
  -out "$rb_tls_dir/rigbridge.crt" \
  -subj "/CN=$rb_host" \
  -addext "subjectAltName=DNS:$rb_host,IP:$rb_ip" \
  -addext "basicConstraints=critical,CA:TRUE" \
  -addext "keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign,cRLSign" \
  -addext "extendedKeyUsage=serverAuth"
```

This creates one self-signed certificate for both the server and its private trust root. Keep the private key on the
RigBridge host. Copy only `rigbridge.crt` to each client and add it to that device's trusted root certificates.
Browsers do not trust a self-signed certificate automatically. The certificate is valid for 825 days, so replace it
before it expires. The home-directory path above is for a manual start. The [sample systemd unit](systemd/rigbridge.service)
uses `ProtectHome=yes`, so place the files outside the home directory and make them readable by the service.

Start RigBridge with direct TLS, binding to the host's reachable IP address:

```sh
# Replace 192.0.2.1 with the radio's USB-network IP address.
rigbridge --radio 192.0.2.1 --web-bind-ip "$rb_ip" --web-port 8765 \
  --tls direct --tls-cert "$rb_tls_dir/rigbridge.crt" --tls-key "$rb_tls_dir/rigbridge.key" \
  --auth local
```

Use `https://$rb_host:8765/` in the browser. The URL must match a DNS name or IP address in the certificate's
subject alternative names. Local authentication prompts for a password when RigBridge starts interactively. If you
choose `--auth off`, restrict access with the network's access controls; any allowed client can operate the radio.
The certificate and key can also be set in the TOML configuration file with `tls_mode = "direct"`, `tls_cert` and
`tls_key`.

## Listen and talk

1. Check the channel, mode and destination on the radio display. Select **Listen** to hear received audio.
   The **Listen level** bar shows the radio's incoming audio before the browser playback volume is applied.
2. Hold **Browser mic PTT** and allow microphone access when prompted. If you released the button to answer
   the prompt, press and hold it again. You can also hold Space when the page has focus outside other controls.
3. Speak while the button shows **Mic transmitting**; its `mm:ss` counter shows elapsed transmit time. Adjust
   **Microphone gain** if the meter shows clipping.
   Check **TRANSMITTING** on the radio status panel to confirm that the radio keyed.
4. Release the button or Space to stop. The last frame count shows how much audio the browser sent to RigBridge.
   At 50 frames per second, 100 frames represent two seconds of audio.

The browser remembers microphone gain and playback volume in cookies for the RigBridge origin.
After a disconnect, wait for **Radio connected** and **Audio path ready**, then press PTT again.

## Install as an app

RigBridge provides a web app manifest and app icons. Open the HTTPS address in the browser, then use its install
command. On iPhone or iPad, use Safari's **Share > Add to Home Screen** action and enable **Open as Web App**.
The certificate must be trusted by the device before the browser can use the microphone. RigBridge has no offline
service worker; it needs a live connection to the service and radio to control or listen to the radio.

## Troubleshooting

| Symptom | What to check |
|---|---|
| **Browser is read-only** | Close the controlling RigBridge tab. The next connected browser takes control. |
| **Radio connected · read-only** | Close the direct radio page and check that RigBridge connects over the radio's USB network. |
| **Permission denied by system** on macOS | Open **System Settings → Privacy & Security → Microphone** and enable the browser. Quit and reopen it if prompted. Also allow microphone access for the RigBridge site in the browser. |
| Microphone unavailable on a LAN address | Use HTTPS with a certificate the device trusts. The HTTP example works on the bridge computer's loopback address. |
| Frames sent but no radio transmission | Check firmware audio linking, the radio address and UDP port 34001. **Listen** uses a separate connection to the radio. |
| FM transmit audio clicks | Check USB cable routing and possible RF pickup. Try moving the cable away from the antenna feed line or adding a suitable ferrite choke. |

After updating an editable installation, restart the RigBridge process for Python changes and reload each
browser tab for JavaScript changes. Select **Listen** again after reloading.

## Configuration

Copy [rigbridge.example.toml](rigbridge.example.toml) and replace its example radio address. Command-line options override file settings.
Check values without opening sockets:

```sh
rigbridge --config /path/to/rigbridge.toml --check-config
```

Use direct TLS with certificate and key files, or put RigBridge behind a TLS reverse proxy and set `tls_mode = "proxy"`.
For network access, use `auth_mode = "local"` or an authenticated reverse proxy. Local authentication prompts for a
password when RigBridge starts interactively. For systemd, set a credential named `rigbridge-password`; the service
reads it from `$CREDENTIALS_DIRECTORY` and never logs it. The [sample systemd unit](systemd/rigbridge.service)
shows where to configure the credential.

Do not bind an unauthenticated service to a LAN address. The service prints a warning if it starts that way.

## Tests

With the development environment active, run the Python tests from the checkout root:

```sh
python -m unittest discover -s tests/host -p rigbridgeTest.py -v
```

The automated tests use a simulated radio. For a manual DMR test, select an authorized echo service or test
destination. For FM, select a suitable test channel and check the audio with a separate receiver. RigBridge does not
select a channel or route traffic into the DMR network.
