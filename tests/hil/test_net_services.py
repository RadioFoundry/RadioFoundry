# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The radio's own services in USB network mode, or over PPP on a radio without USB (opt-in: --allow-usb-switch):
mDNS / DNS-SD (docs/spec/mdns.md) and TFTP (docs/spec/tftp.md). Each test switches the radio to the network adapter
(or brings PPP up), works over UDP at its address, and switches it back to serial, as test_usb_network.py does.

  test_mdns          rfoundry-<id>.local resolves to the radio's address (the system resolver: mDNSResponder on macOS,
                     nss-mdns on Linux), and the _rfoundry-debug._udp instance is browsed and resolved to port 3334 with
                     its TXT record: with dns-sd (macOS) or python zeroconf, whichever is there; skips without both
  test_tftp_read     info.txt, one read of codeplug.bin checked against the fast codeplug protocol's block CRCs,
                     the current channel's record matching the view
  test_tftp_write    with --allow-codeplug-write and --full-transfer: codeplug.bin with the HIL zone's DMR channel
                     renamed written whole and read back; the block CRCs show nothing else changed, and the fast
                     protocol writes the old name back. No codeplug is saved to a file.

Nothing is transmitted. Firmware with CONFIG_MDNS / CONFIG_TFTP (the features list says)."""
import contextlib
import ipaddress
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time

import pytest

from rfoundry_hil import as_int, host_network_kind, ppp_network, skip
import cps_client
import hil_zone
import tftp_client

from test_usb_network import INDIVIDUAL_NET, PERIPHERAL_NET, _udp_link

QDMR = cps_client.REGIONS["qdmr"]
IMAGE = 0xAEE60
BLKSIZE = 554           # the largest the radio takes (docs/spec/tftp.md 1)


@contextlib.contextmanager
def network_mode(radio):
    """The radio as a network adapter for the duration, or PPP on its serial host port on a radio without one
    (rfoundry_hil.host_network_kind): yields (debug link over UDP, radio address, DMR ID)"""
    own_id = int(radio.view(["dmr"]).get("dmr.own_id", "0"))
    assert 0 < own_id < (1 << 24), "no DMR ID: the gateway can't make an address"
    if host_network_kind(radio) == "ppp":
        with ppp_network(radio, own_id) as (udp, _, radio_ip):
            yield udp, radio_ip, own_id
        return
    host_ip = ipaddress.IPv4Address(PERIPHERAL_NET | own_id)
    radio_ip = str(ipaddress.IPv4Address(INDIVIDUAL_NET | own_id))
    radio.link.usb_network(True)
    radio.link.close()
    udp = None
    try:
        udp = _udp_link(radio_ip, 30)
        assert udp is not None, f"no debug link over UDP at {radio_ip} within 30 s (DHCP on the host's adapter?)"
        yield udp, radio_ip, own_id
    finally:
        if udp is not None:
            try:
                udp.usb_network(False)
            except Exception:
                pass
            udp.close()
        if not radio.serial_back(20):
            again = _udp_link(radio_ip, 10)
            if again is not None:
                again.usb_network(False)
                again.close()
            assert radio.serial_back(20), "the radio didn't come back as a serial port"


def need(radio, feature):
    if feature not in radio.features():
        skip("not_built", f"built without CONFIG_{feature}")


def _run_for(cmd, seconds, until=None):
    """Output of a command that never ends by itself (dns-sd), after seconds or once `until` matches it"""
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = ""
    end = time.monotonic() + seconds
    fd = p.stdout.fileno()
    os.set_blocking(fd, False)     # raw reads: a text-mode read of an empty non-blocking pipe fails on Python 3.12
    try:
        while time.monotonic() < end:
            try:
                chunk = os.read(fd, 65536).decode(errors="replace")
            except BlockingIOError:
                chunk = ""
            if chunk:
                out += chunk
                if until is not None and re.search(until, out):
                    break
            time.sleep(0.1)
    finally:
        p.kill()
        p.wait()
    return out


def _legacy_query(radio_ip, host):
    """The A record for host, asked of the radio with a legacy unicast mDNS query: the address, None if no answer"""
    q = struct.pack(">6H", 0x4f44, 0, 1, 0, 0, 0)
    for label in host.split("."):
        q += bytes([len(label)]) + label.encode()
    q += b"\0" + struct.pack(">HH", 1, 1)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.settimeout(2)
        for _ in range(3):
            s.sendto(q, (radio_ip, 5353))
            try:
                d, _a = s.recvfrom(1500)
            except socket.timeout:
                continue
            if len(d) >= 16 and d[:2] == q[:2] and struct.unpack(">H", d[6:8])[0] > 0:
                return socket.inet_ntoa(d[-4:])     # the answer's A record data ends the message
    return None


def _browse_dns_sd(service):
    """(instance, port, txt dict) with macOS dns-sd, None if not found"""
    out = _run_for(["dns-sd", "-B", service, "local."], 8, r"Add\s.*" + re.escape(service))
    m = re.search(r"Add\s+\S+\s+\S+\s+local\.\s+" + re.escape(service) + r"\.\s+(.+)", out)
    if not m:
        return None, out
    name = m.group(1).strip()
    out2 = _run_for(["dns-sd", "-L", name, service, "local."], 8, r"can be reached at")
    m2 = re.search(r"can be reached at\s+(\S+):(\d+)", out2)
    if not m2:
        return None, out + out2
    txt = dict(re.findall(r"(\w+)=(\S+)", out2.split("can be reached at", 1)[1]))
    return (name, int(m2.group(2)), txt, m2.group(1)), out + out2


def _browse_zeroconf(service):
    try:
        from zeroconf import ServiceBrowser, Zeroconf
    except ImportError:
        return None, "zeroconf not installed"
    zc = Zeroconf()
    found = []

    class Listener:
        def add_service(self, z, t, name):
            found.append(name)

        def update_service(self, z, t, name):
            pass

        def remove_service(self, z, t, name):
            pass

    try:
        ServiceBrowser(zc, service + ".local.", Listener())
        end = time.monotonic() + 8
        while not found and time.monotonic() < end:
            time.sleep(0.2)
        if not found:
            return None, "zeroconf found nothing"
        info = zc.get_service_info(service + ".local.", found[0], timeout=5000)
        if info is None:
            return None, f"zeroconf could not resolve {found[0]}"
        txt = {k.decode(): (v or b"").decode() for k, v in info.properties.items()}
        name = found[0][:-len(service + ".local.") - 1]
        return (name, info.port, txt, info.server), "zeroconf"
    finally:
        zc.close()


@pytest.mark.feature("mdns")
@pytest.mark.usb_switch
def test_mdns(radio):
    need(radio, "MDNS")
    have_dns_sd = shutil.which("dns-sd") is not None
    with network_mode(radio) as (udp, radio_ip, own_id):
        host = f"rfoundry-{own_id}.local"
        v = udp.view(["net_svc"])
        # probing and announcing take about 3 s after the link comes up
        end = time.monotonic() + 10
        while v.get("mdns.state") != "3" and time.monotonic() < end:
            time.sleep(0.5)
            v = udp.view(["net_svc"])
        assert v.get("mdns.state") == "3" and v.get("mdns.name") == f"rfoundry-{own_id}", v

        addr = None
        for _ in range(10):
            try:
                addr = socket.gethostbyname(host)
                break
            except OSError:
                time.sleep(1)
        if addr is None and sys.platform.startswith("linux"):
            print(f"{host} doesn't resolve through the system resolver (no nss-mdns?)")
        else:
            assert addr == radio_ip, f"{host} -> {addr}, expected {radio_ip}"

        if have_dns_sd:
            res, log = _browse_dns_sd("_rfoundry-debug._udp")
        else:
            res, log = _browse_zeroconf("_rfoundry-debug._udp")
            if res is None and log == "zeroconf not installed":
                skip("bench", "neither dns-sd nor python zeroconf: the name resolved, browsing not checked")
        assert res is not None, f"_rfoundry-debug._udp not browsed or resolved: {log}"
        name, port, txt, target = res
        assert port == 3334, res
        assert target.rstrip(".").lower() == host.lower(), res
        assert f"({own_id})" in name, res
        assert txt.get("id") == str(own_id) and txt.get("board") and txt.get("fw"), res
        # The host's resolver may answer from what the radio announced and never ask it: one query of our own (a
        # legacy unicast one, RFC 6762 6.7) checks that the radio answers and counts it
        assert _legacy_query(radio_ip, host) == radio_ip, f"no legacy unicast answer for {host} from {radio_ip}"
        v2 = udp.view(["net_svc"])
        assert as_int(v2.get("mdns.queries"), 0) > 0 and as_int(v2.get("mdns.conflicts"), 0) == 0, v2
        print(f"mDNS: {host} = {addr}, instance {name!r}, TXT {txt}, {v2.get('mdns.queries')} queries")


def _read_image(radio_ip):
    d = tftp_client.get(radio_ip, "codeplug.bin", blksize=BLKSIZE)
    assert len(d) == IMAGE, f"codeplug.bin is {len(d)} bytes"
    return bytearray(d) + bytearray(b"\xff" * (cps_client.IMAGE_SIZE - IMAGE))


@pytest.mark.feature("tftp")
@pytest.mark.usb_switch
def test_tftp_read(radio):
    """info.txt, and one GET of codeplug.bin checked against the flash by the fast codeplug protocol's block CRCs
    (debuglink.md 3.20; a block read only where its CRC differs), back on USB serial after"""
    need(radio, "TFTP")
    from test_cps import check_against_flash, fast
    core = radio.core()
    with network_mode(radio) as (udp, radio_ip, own_id):
        info = tftp_client.get(radio_ip, "info.txt").decode()
        fields = dict(line.split(": ", 1) for line in info.strip().splitlines())
        assert fields.get("dmr_id") == str(own_id) and fields.get("radio_ip") == radio_ip, info
        t0 = time.monotonic()
        a = _read_image(radio_ip)
        took = time.monotonic() - t0
        v = udp.view(["net_svc"])
        assert as_int(v.get("tftp.reads"), 0) >= 2 and as_int(v.get("tftp.timeouts"), 0) == 0, v
    summed, read = fast(radio, lambda link: check_against_flash(link, a, QDMR))
    print(f"codeplug.bin: {IMAGE} bytes in {took:.1f} s; fast protocol: {summed} block CRCs, {read} blocks read; "
          f"info.txt:\n{info}")
    if core.get("codeplug") == "open-firmware" and core.get("vfo") != "1" and as_int(core.get("channel_number"), 0):
        ch = cps_client.decode_channel(a, as_int(core["channel_number"]))
        assert ch is not None and ch["name"] == core["channel_name"], (ch, core.get("channel_name"))


@pytest.mark.feature("tftp")
@pytest.mark.usb_switch
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_tftp_write(radio, pytestconfig):
    """Opt-in (--full-transfer: codeplug.bin is the whole image, so a write is a whole-image round trip): GET
    codeplug.bin, PUT it with the HIL zone's DMR channel renamed, GET it again and compare, and a wrong file refused.
    Back on USB serial, the fast protocol's block CRCs, taken before, show only the record changed; it writes the old
    name back and every block is as before."""
    need(radio, "TFTP")
    if not pytestconfig.getoption("--full-transfer"):
        skip("opt_in", "a TFTP codeplug write is a whole-image round trip: run with --full-transfer")
    from test_cps import fast, fast_before, name_back, only_record_changed
    radio.hil_channel("dmr")        # the channel renamed: the HIL zone's, never one of the user's
    number = as_int(radio.core().get("channel_number"), 0)
    before = fast(radio, lambda link: fast_before(link, number))
    written = {}
    # From the write on, the name goes back whatever fails: a channel left renamed would stay outside the HIL zone
    try:
        with network_mode(radio) as (udp, radio_ip, own_id):
            if as_int(udp.view(["net_svc"]).get("tftp.write_allowed"), 1) == 0:
                skip("state", "TFTP codeplug writes are off on the radio (Settings > Connections)")
            t0 = time.monotonic()
            first = _read_image(radio_ip)
            t_get = time.monotonic() - t0
            ch = cps_client.decode_channel(first, number)
            assert ch and ch["name"] in hil_zone.SPEC_NAMES, f"channel {number} isn't the HIL zone's: {ch}"
            edited = bytearray(first)
            cps_client.set_channel_name(edited, number, "HIL TFTP")
            written["old"] = ch["name"]
            t0 = time.monotonic()
            try:
                tftp_client.put(radio_ip, "codeplug.bin", bytes(edited[:IMAGE]), blksize=BLKSIZE)
            except tftp_client.TftpError as e:
                # docs/spec/tftp.md: a codeplug.bin write needs a staging area that holds the whole image
                if "no staging area" in str(e):
                    skip("no_hw", f"the radio has no staging area for a TFTP codeplug write ({e})")
                raise
            t_put = time.monotonic() - t0
            back = _read_image(radio_ip)
            d = cps_client.compare(edited, back, QDMR)
            assert not d, f"read back differs at {len(d)} bytes, first {[(hex(x), y, z) for x, y, z in d[:4]]}"
            v = udp.view(["net_svc"])
            assert as_int(v.get("tftp.writes"), 0) >= 1, v
            # a wrong file is refused and changes nothing (the block CRCs below)
            with pytest.raises(tftp_client.TftpError):
                tftp_client.put(radio_ip, "codeplug.bin", b"\x00" * 1000, blksize=BLKSIZE)
        fast(radio, lambda link: only_record_changed(link, before, number, edited))
    finally:
        if "old" in written:
            fast(radio, lambda link: name_back(link, number, written["old"], before))
    print(f"TFTP: GET {IMAGE} bytes in {t_get:.1f} s, PUT {IMAGE} in {t_put:.1f} s, GET again; fast protocol: "
          f"{3 * len(before[0])} block CRCs and the name back")
