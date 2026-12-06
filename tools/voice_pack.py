#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""voice_pack: build a voice prompt phrase pack and write it to a radio (docs/spec/voice-prompts.md).

The phrases come from a speech engine on this computer or from a folder of recordings; nothing spoken is kept in the
repository. The phrase list is core/radio/vprompt_phrases.h, which the firmware reads too.

    voice_pack.py build OUT --engine espeak|piper|sapi [--voice NAME] [--lang en]   from a speech engine
    voice_pack.py build OUT --wav DIR                                                from recordings, <id>-<name>.wav
    voice_pack.py write PACK [--port PORT]                                           to the radio (fast CPS protocol)
    voice_pack.py info PACK                                                          what a pack holds
    voice_pack.py list                                                               the phrases and their file names
    voice_pack.py vectors DIR                                                        the host test's pack (tests/host)
    voice_pack.py --self-test

Engines: espeak-ng (or espeak), Piper (--voice: the .onnx model), or Windows' own voices (sapi, through
powershell.exe, also from WSL; --voice: an installed voice's name). Recordings: any WAV, mono or stereo, any rate;
named <id>-<name>.wav as `list` prints them (12-channel.wav). Each phrase is resampled to 8 kHz mono (ffmpeg when it is
on the PATH, else a filter here), trimmed of silence at both ends, faded and normalized, then IMA ADPCM encoded.
"""
import argparse
import array
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PHRASES_H = os.path.join(ROOT, "core", "radio", "vprompt_phrases.h")

MAGIC = b"RFVP"
FORMAT = 1
CODEC_IMA4 = 1
RATE = 8000
HEADER = 32
BLOCK = 4096
PEAK = 29000            # normalized peak (the radio scales it by the beep level)
SILENCE = 0.03          # of the peak: quieter than this at either end is trimmed
PAD_S = 0.015           # silence kept before and after the speech
FADE_S = 0.005

STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
         107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
         876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
         5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
         27086, 29794, 32767]
INDEX_STEP = [-1, -1, -1, -1, 2, 4, 6, 8]


class PackError(Exception):
    pass


# ---- the phrase list ----

def phrases(path=PHRASES_H):
    """[(id, name, text)] from vprompt_phrases.h, in ID order: name is the C name without VP_, lower case"""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = re.match(r'\s*VP\((VP_\w+),\s*"([^"]*)"\)', line)
            if m:
                out.append((len(out), m.group(1)[3:].lower(), m.group(2)))
    if not out:
        raise PackError("no phrases in %s" % path)
    return out


def file_name(pid, name):
    return "%d-%s.wav" % (pid, name)


# ---- IMA ADPCM (the 1992 IMA recommendation; core/dsp/ima_adpcm.c is the firmware's) ----

def decode_code(state, code):
    pred, index = state
    step = STEPS[index]
    diff = step >> 3
    if code & 4:
        diff += step
    if code & 2:
        diff += step >> 1
    if code & 1:
        diff += step >> 2
    pred = pred - diff if code & 8 else pred + diff
    pred = max(-32768, min(32767, pred))
    index = max(0, min(88, index + INDEX_STEP[code & 7]))
    return (pred, index)


def encode(pcm):
    """(predictor, step index, codes bytes, decoded samples) for a list of int16 samples, starting from 0, 0"""
    state = (0, 0)
    codes, decoded = bytearray((len(pcm) + 1) // 2), []
    for i, s in enumerate(pcm):
        pred, index = state
        diff, step, code = s - pred, STEPS[index], 0
        if diff < 0:
            code, diff = 8, -diff
        if diff >= step:
            code |= 4
            diff -= step
        step >>= 1
        if diff >= step:
            code |= 2
            diff -= step
        step >>= 1
        if diff >= step:
            code |= 1
        state = decode_code(state, code)
        decoded.append(state[0])
        codes[i // 2] |= code << 4 if i & 1 else code
    return 0, 0, bytes(codes), decoded


def decode(pred, index, codes, samples):
    state, out = (pred, index), []
    for i in range(samples):
        state = decode_code(state, (codes[i // 2] >> 4) if i & 1 else codes[i // 2] & 15)
        out.append(state[0])
    return out


# ---- audio in ----

def read_wav(path):
    """(rate, mono int16 samples)"""
    with wave.open(path, "rb") as w:
        if w.getsampwidth() != 2:
            raise PackError("%s: %d-bit samples; 16-bit PCM WAV only" % (path, 8 * w.getsampwidth()))
        ch, rate = w.getnchannels(), w.getframerate()
        a = array.array("h", w.readframes(w.getnframes()))
    if sys.byteorder == "big":
        a.byteswap()
    if ch > 1:
        a = array.array("h", [sum(a[i:i + ch]) // ch for i in range(0, len(a), ch)])
    return rate, list(a)


def resample(samples, rate):
    """To 8 kHz: a windowed-sinc low-pass at 3.4 kHz evaluated at each output sample (short clips: fast enough)"""
    if rate == RATE:
        return samples
    taps, cut = 24, 3400.0 / rate
    ratio = rate / RATE
    n_out = int(len(samples) / ratio)
    out = []
    for k in range(n_out):
        t = k * ratio
        c = int(t)
        acc = 0.0
        for j in range(c - taps, c + taps + 1):
            if 0 <= j < len(samples):
                x = t - j
                w = 0.5 + 0.5 * math.cos(math.pi * x / (taps + 1))
                acc += samples[j] * w * (2 * cut if x == 0 else math.sin(2 * math.pi * cut * x) / (math.pi * x))
        out.append(int(max(-32768, min(32767, round(acc)))))
    return out


def load_8k(path):
    """A WAV as 8 kHz mono int16: through ffmpeg when it is installed, else read_wav and resample"""
    ff = shutil.which("ffmpeg")
    if ff:
        r = subprocess.run([ff, "-v", "error", "-i", path, "-f", "s16le", "-ac", "1", "-ar", str(RATE), "-"],
                           capture_output=True)
        if r.returncode == 0:
            a = array.array("h", r.stdout)
            if sys.byteorder == "big":
                a.byteswap()
            return list(a)
    rate, s = read_wav(path)
    return resample(s, rate)


def condition(pcm):
    """Trimmed of silence at both ends (a little kept), faded in and out, normalized to PEAK"""
    peak = max((abs(x) for x in pcm), default=0)
    if peak == 0:
        return []
    th = peak * SILENCE
    lo = next(i for i, x in enumerate(pcm) if abs(x) > th)
    hi = len(pcm) - next(i for i, x in enumerate(reversed(pcm)) if abs(x) > th)
    pad = int(PAD_S * RATE)
    pcm = pcm[max(0, lo - pad):min(len(pcm), hi + pad)]
    gain = PEAK / peak
    fade = int(FADE_S * RATE)
    out = []
    for i, x in enumerate(pcm):
        g = gain * min(1.0, (i + 1) / fade, (len(pcm) - i) / fade)
        out.append(int(max(-32768, min(32767, round(x * g)))))
    return out


# ---- speech engines: one WAV per phrase into a folder ----

def wslpath_w(path):
    """A path as Windows sees it (WSL: wslpath -w; on Windows itself the path)"""
    if os.name == "nt":
        return path
    return subprocess.run(["wslpath", "-w", path], capture_output=True, text=True, check=True).stdout.strip()


def speak_all(engine, voice, lang, items, out_dir):
    """items [(id, name, text)]: write out_dir/<file_name> for each"""
    if engine == "espeak":
        exe = shutil.which("espeak-ng") or shutil.which("espeak")
        if not exe:
            raise PackError("espeak-ng is not installed (Debian/Ubuntu: sudo apt install espeak-ng)")
        for pid, name, text in items:
            subprocess.run([exe, "-v", voice or lang, "-s", "150", "-w", os.path.join(out_dir, file_name(pid, name)),
                            text], check=True, capture_output=True)
    elif engine == "piper":
        exe = shutil.which("piper")
        if not exe or not voice:
            raise PackError("Piper needs the piper program on the PATH and --voice MODEL.onnx")
        for pid, name, text in items:
            subprocess.run([exe, "--model", voice, "--output_file", os.path.join(out_dir, file_name(pid, name))],
                           input=text, text=True, check=True, capture_output=True)
    elif engine == "sapi":
        wsl_ps = "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"	# WSL without the Windows PATH
        exe = shutil.which("powershell.exe") or shutil.which("powershell") or (wsl_ps if os.path.exists(wsl_ps) else None)
        if not exe:
            raise PackError("powershell.exe not found: the sapi engine runs on Windows or WSL")
        q = lambda s: "'" + s.replace("'", "''") + "'"
        lines = ["Add-Type -AssemblyName System.Speech",
                 "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer",
                 "$f = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(8000, "
                 "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)"]
        if voice:
            lines.append("$s.SelectVoice(%s)" % q(voice))
        for pid, name, text in items:
            lines += ["$s.SetOutputToWaveFile(%s, $f)" % q(wslpath_w(os.path.join(out_dir, file_name(pid, name)))),
                      "$s.Speak(%s)" % q(text)]
        lines.append("$s.SetOutputToNull()")
        script = os.path.join(out_dir, "speak.ps1")
        with open(script, "w", encoding="utf-8-sig") as f:
            f.write("\r\n".join(lines) + "\r\n")
        r = subprocess.run([exe, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", wslpath_w(script)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise PackError("powershell: %s" % (r.stderr.strip() or r.stdout.strip()))
    else:
        raise PackError("unknown engine %s" % engine)


# ---- the pack ----

def build_pack(clips, count, lang="en"):
    """clips {id: int16 samples}: the pack's bytes (voice-prompts.md 1)"""
    table, data = bytearray(8 * count), bytearray()
    at = HEADER + 8 * count
    for pid in range(count):
        pcm = clips.get(pid)
        if not pcm:
            continue
        pred, index, codes, _ = encode(pcm)
        struct.pack_into("<II", table, 8 * pid, at + len(data), len(pcm))
        data += struct.pack("<hBB", pred, index, 0) + codes
    length = HEADER + len(table) + len(data)
    head = struct.pack("<4sBBHHHIII4s4x", MAGIC, FORMAT, CODEC_IMA4, RATE, count, 0, length,
                       zlib.crc32(table), zlib.crc32(data), lang.encode()[:4])
    return head + bytes(table) + bytes(data)


def parse_pack(pack):
    """(header dict, {id: (pred, index, codes, samples)}); raises PackError on what the radio would refuse"""
    if len(pack) < HEADER or pack[:4] != MAGIC:
        raise PackError("not a phrase pack (no RFVP magic)")
    magic, fmt, codec, rate, count, _, length, tcrc, dcrc, lang = struct.unpack_from("<4sBBHHHIII4s", pack)
    if fmt != FORMAT or codec != CODEC_IMA4 or rate != RATE or count == 0 or length != len(pack):
        raise PackError("header: format %d, codec %d, rate %d, count %d, length %d of %d" %
                        (fmt, codec, rate, count, length, len(pack)))
    tend = HEADER + 8 * count
    if zlib.crc32(pack[HEADER:tend]) != tcrc:
        raise PackError("the table's CRC doesn't match")
    if zlib.crc32(pack[tend:]) != dcrc:
        raise PackError("the clip data's CRC doesn't match")
    clips = {}
    for pid in range(count):
        off, samples = struct.unpack_from("<II", pack, HEADER + 8 * pid)
        if samples == 0:
            continue
        nb = (samples + 1) // 2
        if off < tend or off + 4 + nb > length:
            raise PackError("phrase %d lies outside the pack" % pid)
        pred, index = struct.unpack_from("<hB", pack, off)
        clips[pid] = (pred, index, pack[off + 4:off + 4 + nb], samples)
    return {"count": count, "length": length, "lang": lang.rstrip(b"\0").decode(errors="replace")}, clips


def clips_from_dir(items, wav_dir, say):
    clips = {}
    for pid, name, text in items:
        for cand in (file_name(pid, name), name + ".wav"):
            p = os.path.join(wav_dir, cand)
            if os.path.exists(p):
                pcm = condition(load_8k(p))
                if pcm:
                    clips[pid] = pcm
                else:
                    say("warning: %s is silent: left out" % cand)
                break
        else:
            say("warning: no recording for %d %r (%s): left out" % (pid, text, file_name(pid, name)))
    return clips


# ---- the radio ----

def write_pack(pack, port=None, say=print, exec_cmd=None):
    """Write the pack into the radio's voice area over the fast codeplug protocol, in direct mode: the header block
    erased first (from here the radio has no pack), the other changed blocks, the header block last; then the area's
    CRCs read back and compared (voice-prompts.md 5). Returns the blocks written"""
    sys.path.insert(0, HERE)
    import cps_fast
    link = cps_fast.open_link(port, exec_cmd)
    try:
        info = link.info()
        base, size = info.get("voice", 0), info.get("voice_size", 0)
        if size == 0:
            raise PackError("the radio has no voice area (its firmware is older, or the board has none)")
        if len(pack) > size:
            raise PackError("the pack is %d bytes, the radio's voice area %d" % (len(pack), size))
        blocks = {}
        for off in range(0, len(pack), BLOCK):
            blocks[base + off] = pack[off:off + BLOCK].ljust(BLOCK, b"\xff")
        sums = link.sums(sorted(blocks))
        changed = [a for a in sorted(blocks) if cps_fast.crc32(blocks[a]) != sums[a][0]]
        if not changed:
            say("the radio already holds this pack")
            return 0
        try:
            link.begin(cps_fast.MODE_DIRECT)
        except cps_fast.FastError as e:
            if e.reason != 6:
                raise
            link.abort()
            link.begin(cps_fast.MODE_DIRECT)
        try:
            link.write_block(base, b"\xff" * HEADER + blocks[base][HEADER:])
            for i, a in enumerate(changed):
                if a != base:
                    link.write_block(a, blocks[a])
                if i % 16 == 15:
                    say("  %d of %d blocks" % (i + 1, len(changed)))
            link.write_block(base, blocks[base])
        except cps_fast.FastError:
            link.abort()
            raise
        link.commit()
        sums = link.sums(sorted(blocks))
        bad = [a for a in sorted(blocks) if cps_fast.crc32(blocks[a]) != sums[a][0]]
        if bad:
            raise PackError("read back: %d block(s) differ, first at %#x" % (len(bad), bad[0]))
        return len(changed) + (base not in changed)
    finally:
        link.close()


# ---- commands ----

def cmd_build(args):
    items = phrases()
    if args.wav:
        clips = clips_from_dir(items, args.wav, print)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            print("speaking %d phrases with %s..." % (len(items), args.engine))
            speak_all(args.engine, args.voice, args.lang, items, tmp)
            clips = clips_from_dir(items, tmp, print)
    if not clips:
        raise PackError("no phrase came out")
    pack = build_pack(clips, len(items), args.lang)
    with open(args.out, "wb") as f:
        f.write(pack)
    secs = sum(len(c) for c in clips.values()) / RATE
    print("%s: %d of %d phrases, %.1f s of speech, %d bytes" % (args.out, len(clips), len(items), secs, len(pack)))


def cmd_info(args):
    with open(args.pack, "rb") as f:
        head, clips = parse_pack(f.read())
    items = phrases()
    print("phrases %d (this firmware knows %d), %d bytes, language %s" % (head["count"], len(items), head["length"],
                                                                         head["lang"]))
    for pid, name, text in items:
        c = clips.get(pid)
        print("  %3d %-16s %s" % (pid, name, "%.2f s" % (c[3] / RATE) if c else "absent"))


def cmd_list(_args):
    for pid, name, text in phrases():
        print("%-22s %s" % (file_name(pid, name), text))


def tone(hz, n, amp=20000):
    return [int(amp * min(1.0, i / 200) * math.sin(2 * math.pi * hz * i / RATE)) for i in range(n)]


def cmd_vectors(args):
    """A synthetic pack for tests/host/vpromptTest.c: phrase i a tone of 300 + 37 i Hz, 400 + 13 i samples (every
    third absent), and the decoded samples of phrase 3, which the C test must play back exactly"""
    items = phrases()
    clips = {pid: tone(300 + 37 * pid, 400 + 13 * pid) for pid, _, _ in items if pid % 3 != 2}
    pack = build_pack(clips, len(items))
    os.makedirs(args.dir, exist_ok=True)
    with open(os.path.join(args.dir, "vp_test.rfvp"), "wb") as f:
        f.write(pack)
    _, parsed = parse_pack(pack)
    pred, index, codes, samples = parsed[3]
    with open(os.path.join(args.dir, "vp_test_3.pcm"), "wb") as f:
        f.write(struct.pack("<%dh" % samples, *decode(pred, index, codes, samples)))


def self_test():
    fails = []

    def ok(cond, what):
        print(("ok   " if cond else "FAIL ") + what)
        if not cond:
            fails.append(what)

    items = phrases()
    ok(items[0] == (0, "0", "zero") and items[10][1] == "point" and len({n for _, n, _ in items}) == len(items),
       "phrases: from vprompt_phrases.h, in ID order, names unique")
    ok(file_name(12, "channel") == "12-channel.wav", "file names")
    sig = tone(440, 4000, 16000)
    _, _, codes, dec = encode(sig)
    ok(decode(0, 0, codes, len(sig)) == dec, "the decoder follows the encoder exactly")
    err = sum((a - b) ** 2 for a, b in zip(sig[100:], dec[100:]))
    ok(10 * math.log10(sum(s * s for s in sig[100:]) / err) > 20, "a tone round trips above 20 dB SNR")
    c = condition([0] * 800 + tone(500, 1600, 5000) + [3] * 800)
    ok(abs(max(abs(x) for x in c) - PEAK) < 400 and len(c) < 1600 + 2 * int(PAD_S * RATE) + 10 and c[0] == 0,
       "condition: trimmed, faded, normalized")
    ok(condition([0] * 100) == [], "condition: silence gives nothing")
    r = resample(tone(1000, 2205, 10000), 22050)
    ok(abs(len(r) - 800) <= 1 and max(abs(x) for x in r[100:-100]) > 8000, "resample: 22.05 kHz to 8 kHz keeps a 1 kHz tone")
    r = resample(tone(6000, 2205, 10000), 22050)
    ok(max(abs(x) for x in r[100:-100]) < 1500, "resample: 6 kHz is filtered out, not folded down")
    clips = {0: tone(300, 501), 5: tone(700, 1200)}
    pack = build_pack(clips, len(items))
    head, parsed = parse_pack(pack)
    ok(head["count"] == len(items) and head["length"] == len(pack) and set(parsed) == {0, 5},
       "pack: header and table, absent phrases 0 0")
    ok(decode(*parsed[0]) == encode(clips[0])[3], "pack: a clip decodes as encoded (odd length)")
    for i, what in ((8, "the table"), (len(pack) - 1, "the clip data")):
        bad = bytearray(pack)
        bad[HEADER + i if i < 100 else i] ^= 1
        try:
            parse_pack(bytes(bad))
            ok(False, "pack: a changed byte in %s is found" % what)
        except PackError:
            ok(True, "pack: a changed byte in %s is found" % what)
    with tempfile.TemporaryDirectory() as tmp:
        for pid, name in ((0, "0"), (12, "channel")):
            with wave.open(os.path.join(tmp, file_name(pid, name)), "wb") as w:
                w.setnchannels(2)
                w.setsampwidth(2)
                w.setframerate(16000)
                t = tone(400, 3200)
                w.writeframes(struct.pack("<%dh" % (2 * len(t)), *[x for s in t for x in (s, s)]))
        got = clips_from_dir(items, tmp, lambda *_: None)
        ok(set(got) == {0, 12} and 1400 < len(got[12]) < 1800, "recordings: by file name, stereo 16 kHz to 8 kHz mono")
        cmd_vectors(argparse.Namespace(dir=tmp))
        with open(os.path.join(tmp, "vp_test.rfvp"), "rb") as f:
            head, parsed = parse_pack(f.read())
        ok(3 in parsed and 2 not in parsed and os.path.getsize(os.path.join(tmp, "vp_test_3.pcm")) == 2 * parsed[3][3],
           "vectors: the pack and phrase 3's samples")
    print("voice_pack self-test %s (%d failures)" % ("PASSED" if not fails else "FAILED", len(fails)))
    return 1 if fails else 0


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    if argv == ["--self-test"]:
        return self_test()
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build", help="build a pack")
    b.add_argument("out")
    src = b.add_mutually_exclusive_group(required=True)
    src.add_argument("--engine", choices=("espeak", "piper", "sapi"))
    src.add_argument("--wav", metavar="DIR")
    b.add_argument("--voice")
    b.add_argument("--lang", default="en")
    w = sub.add_parser("write", help="write a pack to the radio")
    w.add_argument("pack")
    w.add_argument("--port")
    i = sub.add_parser("info", help="what a pack holds")
    i.add_argument("pack")
    sub.add_parser("list", help="the phrases and their file names")
    v = sub.add_parser("vectors", help="the host test's pack")
    v.add_argument("dir")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "build":
            cmd_build(args)
        elif args.cmd == "write":
            with open(args.pack, "rb") as f:
                pack = f.read()
            parse_pack(pack)
            n = write_pack(pack, args.port)
            print("wrote %d block(s); the radio reads the pack again now" % n)
        elif args.cmd == "info":
            cmd_info(args)
        elif args.cmd == "list":
            cmd_list(args)
        elif args.cmd == "vectors":
            cmd_vectors(args)
    except (PackError, OSError, subprocess.CalledProcessError) as e:
        print("voice_pack: %s" % e, file=sys.stderr)
        return 1
    except Exception as e:  # cps_fast.FastError
        if type(e).__name__ == "FastError":
            print("voice_pack: %s" % e, file=sys.stderr)
            return 1
        raise
    return 0


if __name__ == "__main__":
    sys.exit(main())
