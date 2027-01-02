#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
DMR data bursts built on the test host, for a bench transmitter that sends 33-byte bursts as given (the bench line
protocol's bench_tx raw job): preamble CSBKs, data headers and rate 1/2 blocks, with the user data the test chose, encrypted or not.
The bench builds the usual packets itself; this is for what it has no job for (a privacy header, an encrypted packet,
a malformed one). Written from ETSI TS 102 361-1 (9.1, 9.2.6, B.1.1, B.3.1, B.3.4, B.3.5, B.3.8, B.3.9) and
TS 102 361-3 (5.6, 7.2); the privacy header is docs/spec/dmr-data.md 13. Pure Python: runs on the test host.

    import dmr_burst
    bursts = dmr_burst.data_bursts(dst, src, sap, user, cc=1, group=False, preambles=2, privacy=None)
    -> list of 33-byte bursts, sent back to back on one slot
    bursts = dmr_burst.udt_bursts(dst, src, b"text", cc=1, group=False)
    -> a Tier III short data message, header and blocks
    bursts = dmr_burst.voice_bursts(dmr_burst.voice_lc(dst, src), cc=1, superframes=4, cs=None)
    -> a headerless voice call (superframes A-F, embedded LC in B-E), cs a wrong embedded LC checksum to send
    dibits = dmr_burst.outbound(cc, seconds, [{"slot": 1, "dst": 9, "src": 1, "start_s": 4, "ambe": frames}])
    -> a repeater's outbound with calls on its slots, as the symbols of a 4FSK transmitter (four a byte)
    dibits = dmr_burst.direct(cc, dst, src, frames)
    -> one call as a radio sends it in direct mode, the same way
"""

DT_VOICE_HEADER, DT_TERMINATOR, DT_CSBK, DT_DATA_HEADER, DT_RATE_12, DT_IDLE = 1, 2, 3, 6, 7, 9
DPF_UNCONFIRMED, DPF_PROPRIETARY = 2, 15
SAP_IP, SAP_PROPRIETARY = 4, 9
CSBKO_PREAMBLE = 0x3D
PRIVACY_MFID = 0x10
T3_C_UDTHD, UDT_FORMAT_ISO8 = 0x1A, 4
MS_DATA_SYNC = 0xD5D7F77FD757
MS_VOICE_SYNC = 0x7F7D5DD57DFD
BS_DATA_SYNC = 0xDFF57D75DF5D
BS_VOICE_SYNC = 0x755FD7DF75F7
IDLE_INFO = bytes.fromhex("ff83df1732094ed1e7cd8a91")    # D.2: the idle message
SLOT_S = 0.030
SLOT_BITS, CACH_BITS = 264, 24
CALL_HEADERS = CALL_TERMINATORS = 3
LCSS_SINGLE, LCSS_FIRST, LCSS_LAST, LCSS_CONTINUATION = 0, 1, 2, 3
AMBE_SILENCE = bytes.fromhex("b9e881526173002a6b")     # one AMBE+2 frame as sent, the drivers' silence frame
TMS_PORT = 4007

# B.3.5 Hamming(15,11,3) and B.3.4 Hamming(13,9,3), by the syndrome each data bit gives (bit 3 = parity bit 0)
_H15113 = (0x9, 0xD, 0xF, 0xE, 0x7, 0xA, 0x5, 0xB, 0xC, 0x6, 0x3)
_H1393 = (0xF, 0xE, 0x7, 0xA, 0x5, 0xB, 0xC, 0x6, 0x3)
_GOLAY23 = 0xC75


def _hamming(data, columns):
    n = len(columns)
    parity = 0
    for i in range(n):
        if (data >> (n - 1 - i)) & 1:
            parity ^= columns[i]
    return (data << 4) | parity


def golay2087(data):
    """B.3.1: 8 data bits, the Golay(23,12) parity of them, then an overall parity bit (20 bits)."""
    r = data << 11
    for b in range(22, 10, -1):
        if r & (1 << b):
            r ^= _GOLAY23 << (b - 11)
    cw = (data << 11) | (r & 0x7FF)
    return (cw << 1) | (bin(cw).count("1") & 1)


def bptc19696(payload):
    """B.1.1: 12 payload octets into the 196 info bits (a list of 0/1, in the order sent)."""
    m = [0] * 196
    idx = lambda r, c: 1 + 15 * r + c
    for n in range(96):
        bit = (payload[n // 8] >> (7 - n % 8)) & 1
        m[idx(0, n + 3) if n < 8 else idx(1 + (n - 8) // 11, (n - 8) % 11)] = bit
    for r in range(9):
        row = 0
        for c in range(11):
            row = (row << 1) | m[idx(r, c)]
        cw = _hamming(row, _H15113)
        for c in range(15):
            m[idx(r, c)] = (cw >> (14 - c)) & 1
    for c in range(15):
        col = 0
        for r in range(9):
            col = (col << 1) | m[idx(r, c)]
        cw = _hamming(col, _H1393)
        for r in range(13):
            m[idx(r, c)] = (cw >> (12 - r)) & 1
    out = [0] * 196
    for k in range(196):
        out[(k * 181) % 196] = m[k]
    return out


def burst(payload, data_type, cc, sync=MS_DATA_SYNC):
    """One 33-byte burst: the BPTC coded payload in bits 0-97 and 166-263, the slot type (color code, data type) in
    98-107 and 156-165, the sync in 108-155."""
    bits = [0] * 264
    info = bptc19696(payload)
    for i, b in enumerate(info):
        bits[i if i < 98 else i + 68] = b
    st = golay2087(((cc & 0x0F) << 4) | (data_type & 0x0F))
    for i in range(10):
        bits[98 + i] = (st >> (19 - i)) & 1
        bits[156 + i] = (st >> (9 - i)) & 1
    for i in range(48):
        bits[108 + i] = (sync >> (47 - i)) & 1
    return bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, 264, 8))


def qr1676(data7):
    """B.3.2: 7 data bits, the QR(17,9) parity of them (generator 0x139), then an overall parity bit (16 bits)."""
    r = data7 << 8
    for b in range(14, 7, -1):
        if r & (1 << b):
            r ^= 0x139 << (b - 8)
    cw = (data7 << 8) | (r & 0xFF)
    return (cw << 1) | (bin(cw).count("1") & 1)


def emb(cc, pi, lcss):
    """9.1.2: the 16-bit EMB of voice bursts B-F."""
    return qr1676(((cc & 0x0F) << 3) | (4 if pi else 0) | (lcss & 3))


def voice_lc(dst, src, group=True, so=0):
    """7.1.1: a group (FLCO 0) or unit to unit (FLCO 3) voice LC, 9 octets."""
    return bytes([0 if group else 3, 0, so]) + dst.to_bytes(3, "big") + src.to_bytes(3, "big")


def _gf_mul(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        a = (a << 1) ^ (0x11D if a & 0x80 else 0)
        b >>= 1
    return r


def full_lc(lc, data_type):
    """B.3.6: the 9 LC octets and their RS(12,9) parity (g(x) = x^3 + 0E x^2 + 38 x + 40), masked for a voice LC header
    or a terminator (B.3.12)."""
    p = [0, 0, 0]
    for octet in lc:
        fb = octet ^ p[0]
        p = [p[1] ^ _gf_mul(fb, 0x0E), p[2] ^ _gf_mul(fb, 0x38), _gf_mul(fb, 0x40)]
    mask = {DT_VOICE_HEADER: 0x96, DT_TERMINATOR: 0x99}[data_type]
    return bytes(lc) + bytes(x ^ mask for x in p)


def embedded_lc(lc, cs=None):
    """B.2.1: the 72 LC bits and their 5-bit checksum (7.1.2.1: the octets' sum mod 31, or cs as given) into the 128
    bits sent in B-E, in air order."""
    if cs is None:
        cs = sum(lc) % 31
    m = [0] * 128
    n = 0
    for r in range(7):
        for c in range(11 if r < 2 else 10):
            m[16 * r + c] = (lc[n // 8] >> (7 - n % 8)) & 1
            n += 1
        if r >= 2:
            m[16 * r + 10] = (cs >> (6 - r)) & 1
        row = 0
        for c in range(11):
            row = (row << 1) | m[16 * r + c]
        cw = _hamming(row, _H15113)
        for c in range(15):
            m[16 * r + c] = (cw >> (14 - c)) & 1
        m[16 * r + 15] = sum(m[16 * r:16 * r + 15]) & 1
    for c in range(16):
        m[112 + c] = sum(m[16 * r + c] for r in range(7)) & 1
    return [m[127 if k == 127 else (16 * k) % 127] for k in range(128)]


def privacy_field(alg, key_id):
    """Voice burst F's 32 embedded bits on an encrypted over (docs/spec/dmr-voice.md 5.1), the first one sent in bit
    31: 11 information bits (the key ID, then the algorithm's low 3 bits), B.2.2.1's single burst BPTC, both rows alike."""
    cw = _hamming((key_id << 3) | (alg & 7), _H15113)
    row = (cw << 1) | (bin(cw).count("1") & 1)
    field = 0
    for i in range(32):
        field |= ((row >> (15 - i // 2)) & 1) << (31 - (i * 17) % 32)
    return field


def embedded_bits(burst33):
    """A 33-byte voice burst's 32 embedded signaling bits (burst bits 116-147), the first one sent in bit 31."""
    return (int.from_bytes(burst33, "big") >> (264 - 148)) & 0xFFFFFFFF


def voice_burst(index, cc, frag=None, ambe=AMBE_SILENCE * 3, pi=False, sync=MS_VOICE_SYNC):
    """Voice burst A-F (index 0-5) of a superframe: three AMBE frames (27 octets) around the voice sync (A) or the EMB
    and 32 embedded signaling bits (B-F; frag, else null)."""
    lcss = (LCSS_SINGLE, LCSS_FIRST, LCSS_CONTINUATION, LCSS_CONTINUATION, LCSS_LAST, LCSS_SINGLE)[index]
    v = [(ambe[i // 8] >> (7 - i % 8)) & 1 for i in range(216)]
    bits = v[:108] + [0] * 48 + v[108:]
    if index == 0:
        for i in range(48):
            bits[108 + i] = (sync >> (47 - i)) & 1
    else:
        e = emb(cc, pi, lcss)
        for i in range(8):
            bits[108 + i] = (e >> (15 - i)) & 1
            bits[148 + i] = (e >> (7 - i)) & 1
        for i, b in enumerate(frag or [0] * 32):
            bits[116 + i] = b
    return bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, 264, 8))


def voice_bursts(lc, cc, superframes, cs=None):
    """A voice call joined late: superframes of bursts A-F with no header or terminator, the embedded LC of lc in each
    B-E (cs: its checksum as given, for one that fails)."""
    e = embedded_lc(lc, cs)
    frags = [e[32 * i:32 * i + 32] for i in range(4)] + [None]
    return [voice_burst(k, cc, frags[k - 1] if k else None) for _ in range(superframes) for k in range(6)]


def call_bursts(lc, cc, ambe, bs=False, headers=CALL_HEADERS):
    """A whole voice call: its headers, the speech (9-octet AMBE+2 frames, filled with silence to a whole
    superframe) and CALL_TERMINATORS terminators, with the base station's sync (bs) or a radio's"""
    data, voice = (BS_DATA_SYNC, BS_VOICE_SYNC) if bs else (MS_DATA_SYNC, MS_VOICE_SYNC)
    frames = len(ambe) // 9
    superframes = -(-frames // 18)
    ambe = bytes(ambe) + AMBE_SILENCE * (18 * superframes - frames)
    e = embedded_lc(lc)
    frags = [None] + [e[32 * i:32 * i + 32] for i in range(4)] + [None]
    return [burst(full_lc(lc, DT_VOICE_HEADER), DT_VOICE_HEADER, cc, data)] * headers + \
        [voice_burst(k % 6, cc, frags[k % 6], ambe[27 * k:27 * k + 27], sync=voice) for k in range(6 * superframes)] + \
        [burst(full_lc(lc, DT_TERMINATOR), DT_TERMINATOR, cc, data)] * CALL_TERMINATORS


def call_seconds(frames):
    """How long a call of that many 20 ms frames is on the air, headers and terminators included"""
    return (CALL_HEADERS + 6 * -(-frames // 18) + CALL_TERMINATORS) * 2 * SLOT_S


def outbound(cc, seconds, calls):
    """A repeater's outbound (4.5, 5.1.1): a CACH and a burst every 30 ms, slots 1 and 2 in turn, idle bursts where no
    call is. calls: {slot, dst, src, start_s, ambe, headers (3)}, group calls, two on one slot never overlapping.
    The CACH says which slot follows and whether the other slot has a call, with the null short LC. Whole short LCs (240 ms), so
    it can be played on repeat."""
    import dmr_cach
    n = -(-round(seconds / SLOT_S) // 8) * 8
    idle = burst(IDLE_INFO, DT_IDLE, cc, BS_DATA_SYNC)
    slots = [None] * n
    for c in calls:
        at = 2 * round(c["start_s"] / (2 * SLOT_S)) + c["slot"] - 1
        for k, b in enumerate(call_bursts(voice_lc(c["dst"], c["src"]), cc, c["ambe"], bs=True,
                                          headers=c.get("headers", CALL_HEADERS))):
            if at + 2 * k >= n or slots[at + 2 * k] is not None:
                raise ValueError(f"the call at {c['start_s']} s on slot {c['slot']} doesn't fit")
            slots[at + 2 * k] = b
    rows = dmr_cach.slc_encode(0)
    lcss = (dmr_cach.LCSS_FIRST, dmr_cach.LCSS_CONT, dmr_cach.LCSS_CONT, dmr_cach.LCSS_LAST)
    out = bytearray()
    for i, b in enumerate(slots):
        other = slots[i + 1] if i + 1 < n else None
        out += dmr_cach.cach_build(other is not None, i & 1, lcss[i % 4], rows[i % 4]).to_bytes(3, "big")
        out += b or idle
    return bytes(out)


def direct(cc, dst, src, ambe, seed=1):
    """A group call in direct mode: a radio's bursts on every other slot. A transmitter that can't unkey between them
    fills the rest with random symbols, as noise to a receiver that follows the bursts."""
    import random
    rnd = random.Random(seed)
    out = bytearray()
    for b in call_bursts(voice_lc(dst, src), cc, ambe):
        out += b + rnd.randbytes((SLOT_BITS + 2 * CACH_BITS) // 8)
    return bytes(out)


def crc16(octets10, mask):
    """B.3.8: CRC-CCITT over 10 octets, inverted, masked (0xCC data header, 0xA5 CSBK)."""
    return crc_ccitt(octets10[:10]) ^ ((mask << 8) | mask)


def crc_ccitt(data):
    """B.3.8: CRC-CCITT over all of data, inverted, no mask."""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return ~crc & 0xFFFF


def udt_bursts(dst, src, data, cc, group=False, a=None, crc_xor=0, damaged=(), lost=()):
    """A Tier III short data message from the control channel (TS 102 361-4 6.6.4; 361-1 8.2.1.8, 8.2.2.5) as ISO 8-bit
    text: the header (C_UDTHD), then 1 to 4 rate 1/2 blocks, the last ending with the CRC-CCITT of them all. a: a
    response is asked for (default: of a single radio). crc_xor: a wrong CRC in blocks that are coded correctly;
    damaged: the blocks (0 the first) sent with more bit errors than their code corrects; lost: the blocks sent as a
    burst with no sync, slot type or data in it."""
    blocks = (len(data) + 2 + 11) // 12
    if not 1 <= blocks <= 4:
        raise ValueError(f"{len(data)} octets: a message holds 1 to 46")
    pad = 12 * blocks - 2 - len(data)
    body = bytes(data) + bytes(pad)
    body += (crc_ccitt(body) ^ crc_xor).to_bytes(2, "big")
    a = not group if a is None else a
    h = bytes([(0x80 if group else 0) | (0x40 if a else 0), UDT_FORMAT_ISO8]) + dst.to_bytes(3, "big") + \
        src.to_bytes(3, "big") + bytes([(2 * pad) << 3 | (blocks - 1), T3_C_UDTHD])
    out = [burst(h + crc16(h, 0xCC).to_bytes(2, "big"), DT_DATA_HEADER, cc)]
    for i in range(blocks):
        b = burst(body[12 * i:12 * i + 12], DT_RATE_12, cc)
        if i in damaged:    # every other bit of the first 96 of the 196: the slot type and the sync stay
            b = bytes(x ^ 0x55 for x in b[:12]) + b[12:]
        if i in lost:
            b = bytes([0x5F]) * 33      # the outer symbols in turn: keyed, and nothing to decode
        out.append(b)
    return out


def crc32(data):
    """B.3.9: the octets of each 16-bit word swapped, polynomial 0x04C11DB7, initial 0."""
    crc = 0
    n = len(data) + (len(data) & 1)
    for i in range(n):
        j = i ^ 1
        crc ^= (data[j] if j < len(data) else 0) << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc


def _with_crc16(ten, mask):
    return bytes(ten) + crc16(ten, mask).to_bytes(2, "big")


def preamble(group, dst, src, follow):
    """A preamble CSBK (9.1.5, 7.2.x): data follows, `follow` CSBKs and headers after it."""
    b = bytes([0x80 | CSBKO_PREAMBLE, 0x00, 0x80 | (0x40 if group else 0), min(follow, 255)]) + \
        dst.to_bytes(3, "big") + src.to_bytes(3, "big")
    return _with_crc16(b, 0xA5)


def unconfirmed_header(group, dst, src, sap, pad, blocks):
    """An unconfirmed data header (9.2.6): `blocks` = every burst after it, the privacy header included."""
    b = bytes([(0x80 if group else 0) | (pad & 0x10) | DPF_UNCONFIRMED, (sap << 4) | (pad & 0x0F)]) + \
        dst.to_bytes(3, "big") + src.to_bytes(3, "big") + bytes([0x80 | blocks, 0])
    return _with_crc16(b, 0xCC)


def privacy_header(sap, alg, key_id=0, mi=0, encrypted=True, mfid=PRIVACY_MFID):
    """The privacy header (docs/spec/dmr-data.md 13.1): the user data's SAP, the MFID, algorithm and encrypted flag,
    the key ID and the message indicator."""
    b = bytes([(sap << 4) | DPF_PROPRIETARY, mfid, ((alg & 0x07) << 4) | (1 if encrypted else 0), key_id, 0, 0]) + \
        mi.to_bytes(4, "big")
    return _with_crc16(b, 0xCC)


def bp_xor(word, data):
    """A 16-bit static keystream over the octets, high octet first (docs/spec/dmr-data.md 13.2)."""
    return bytes(d ^ ((word >> 8) if i % 2 == 0 else (word & 0xFF)) for i, d in enumerate(data))


def data_bursts(dst, src, sap, user, cc=1, group=False, preambles=2, privacy=None, first_sap=None):
    """An unconfirmed packet as bursts: preambles, the header, the privacy header when `privacy` is a dict of
    privacy_header()'s arguments other than sap (its "word" key, when given, encrypts the user data with bp_xor), then
    the rate 1/2 blocks with the CRC-32. first_sap: the first header's SAP when it isn't the user data's (9: the
    privacy header carries it)."""
    data = bytes(user)
    heads = []
    if privacy is not None:
        p = dict(privacy)
        word = p.pop("word", None)
        if word is not None:
            data = bp_xor(word, data)
        heads.append(privacy_header(sap, **p))
    blocks = -(-(len(data) + 4) // 12)
    pad = blocks * 12 - 4 - len(data)
    body = data + bytes(pad)
    body += crc32(body).to_bytes(4, "little")
    out = [burst(preamble(group, dst, src, preambles - 1 - i + 1 + len(heads) + blocks), DT_CSBK, cc)
           for i in range(preambles)]
    out.append(burst(unconfirmed_header(group, dst, src, sap if first_sap is None else first_sap, pad,
                                        len(heads) + blocks), DT_DATA_HEADER, cc))
    out += [burst(h, DT_DATA_HEADER, cc) for h in heads]
    out += [burst(body[i:i + 12], DT_RATE_12, cc) for i in range(0, len(body), 12)]
    return out


def _checksum(b):
    s = sum(int.from_bytes(b[i:i + 2], "big") for i in range(0, len(b) - 1, 2)) + (b[-1] << 8 if len(b) % 2 else 0)
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def ip_address(dmr_id, group=False):
    """The IPv4 address of a DMR ID (TS 102 361-3 5.6): 12.x.y.z, a group 225.x.y.z."""
    return bytes([225 if group else 12]) + dmr_id.to_bytes(3, "big")


def udp_ipv4(src_id, dst_id, sport, dport, payload, group=False, ident=1):
    """IPv4 / UDP without options (SAP 4 user data), both checksums set."""
    src, dst = ip_address(src_id), ip_address(dst_id, group)
    udp_len = 8 + len(payload)
    ip = bytearray([0x45, 0]) + (20 + udp_len).to_bytes(2, "big") + ident.to_bytes(2, "big") + bytes(2) + \
        bytes([1 if group else 64, 17, 0, 0]) + src + dst
    ip[10:12] = _checksum(ip).to_bytes(2, "big")
    udp = bytearray(sport.to_bytes(2, "big") + dport.to_bytes(2, "big") + udp_len.to_bytes(2, "big") + bytes(2)) + \
        bytes(payload)
    c = _checksum(src + dst + bytes([0, 17]) + udp_len.to_bytes(2, "big") + bytes(udp))
    udp[6:8] = (c or 0xFFFF).to_bytes(2, "big")
    return bytes(ip + udp)


def tms_text(text, seq=1, ack=False):
    """A text message on UDP 4007: the length, the header octets and the text in UTF-16LE (docs/spec/dmr-data.md)."""
    body = bytes([0xE0 if ack else 0xA0, 0x00, 0x80 | (seq & 0x1F), 0x04]) + text.encode("utf-16-le")
    return len(body).to_bytes(2, "big") + body


def _self_test():
    # B.3.1: data 0 codes to 0; every codeword differs from the others in at least 8 bits
    assert golay2087(0) == 0
    cws = [golay2087(d) for d in range(256)]
    assert min(bin(a ^ b).count("1") for i, a in enumerate(cws) for b in cws[i + 1:]) == 8
    # Every row and column of the matrix is a codeword: a zero payload codes to zero, a burst is 33 octets
    assert bptc19696(bytes(12)) == [0] * 196
    assert len(burst(bytes(12), DT_DATA_HEADER, 1)) == 33
    h = unconfirmed_header(False, 1, 2, SAP_IP, 0, 3)
    assert crc16(h, 0xCC) == int.from_bytes(h[10:12], "big")
    assert bp_xor(0x1F00, bp_xor(0x1F00, b"abc")) == b"abc"
    # B.3.2: every EMB codeword differs from the others in at least 6 bits
    qs = [qr1676(d) for d in range(128)]
    assert min(bin(a ^ b).count("1") for i, a in enumerate(qs) for b in qs[i + 1:]) == 6
    v = voice_bursts(voice_lc(9, 1), 1, 2)
    assert len(v) == 12 and all(len(b) == 33 for b in v)
    # B.3.8 over any length; a message's blocks, and the damage and the wrong CRC a test asks for
    assert crc_ccitt(b"123456789") == 0x31C3 ^ 0xFFFF
    assert crc_ccitt(b"zero  aehk") == 0
    assert [len(udt_bursts(1, 2, bytes(n), 1)) for n in (1, 10, 11, 22, 46)] == [2, 2, 3, 3, 5]
    good, wrong = udt_bursts(1, 2, b"text", 1), udt_bursts(1, 2, b"text", 1, crc_xor=1)
    assert good[0] == wrong[0] and good[1] != wrong[1]
    assert udt_bursts(1, 2, b"text", 1, damaged=(0,))[1][12:] == good[1][12:]
    # B.3.6: a codeword with its mask off is a multiple of g(x), so its three syndromes are 0
    for dt, mask in ((DT_VOICE_HEADER, 0x96), (DT_TERMINATOR, 0x99)):
        cw = full_lc(voice_lc(9, 1), dt)
        for root in (2, 4, 8):
            acc = 0
            for octet in cw[:9] + bytes(x ^ mask for x in cw[9:]):
                acc = _gf_mul(acc, root) ^ octet
            assert acc == 0
    c = {"slot": 2, "dst": 9, "src": 1, "start_s": 0.24, "ambe": AMBE_SILENCE * 20}
    o = outbound(1, 1.92, [c])
    assert len(o) == 64 * 36                                        # 30 ms: 24 + 264 bits
    kinds = [int.from_bytes(o[36 * i + 3:36 * i + 36], "big") >> 108 & (1 << 48) - 1 for i in range(64)]
    assert all(k == BS_DATA_SYNC for k in kinds[::2])                # slot 1 idle
    assert kinds[9 + 2 * 3] == kinds[9 + 2 * 9] == BS_VOICE_SYNC     # headers, then A of each superframe
    assert kinds[9 + 2 * 15] == BS_DATA_SYNC                         # its terminators
    try:
        outbound(1, 1.92, [c, dict(c, start_s=0.6)])
        raise AssertionError("two calls at once on a slot")
    except ValueError:
        pass
    assert len(direct(1, 9, 1, AMBE_SILENCE * 18)) == 12 * 72        # 60 ms a burst
    print("dmr_burst self-test ok")


if __name__ == "__main__":
    _self_test()
