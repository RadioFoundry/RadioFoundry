# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""rfoundry command line (tools/rfoundry/README.md)."""
import argparse
import json
import os
import random
import re
import sys
import threading
import time
import urllib.request
import uuid

from . import __version__, boards, bootkey, codecsave, debuglink, manifest as mf, plan as planmod, state, stockfw
from . import dfu as dfumod
from . import release as relmod
from . import origversion, serialflash, stubroute, usbymodem
from . import anytone as atmod
from . import stamp as stampmod

EPILOG = """\
examples:
  rfoundry flash --release latest                       download the newest release and flash it
  rfoundry flash rfoundry-dm1701-v26.11.bin                  a downloaded image (its .json manifest next to it)
  rfoundry flash --release v26.11 --dry-run             print exactly which sectors would be erased and written
  rfoundry flash --release latest --stock "DM-1701(CSV)-V02.06.bin"
                                                        also write the codec from your stock firmware file
  rfoundry probe                                        ask the radio (running RadioFoundry) whether its codec can be kept
  rfoundry key --stock "DM-1701(CSV)-V02.06.bin" --save derive the bootloader key from the stock file, keep it
  rfoundry key --save                                   read it from the radio instead (running RadioFoundry)
  rfoundry flash rfoundry-dm1801pro-v26.11.bin --port /dev/ttyUSB0
                                                        a DM-1801 Pro over its programming cable (the stub when it
                                                        runs RadioFoundry with stub entry, else Baofeng's update mode)

entering the bootloader: rfoundry says how for the radio (the steps are each radio's own, as on the web flasher).
"""



def stock_hint(board=None, key=False):
    """Which stock files give the codec (and the key): the board's, or every radio's when the board isn't known. Files
    for another radio that give the codec only (an MD-9600 file for the DM-1701) are named by radio and count, unless
    the hint is for the key (key=True), which they never give"""
    bs = [board] if board else [b for _, b in sorted(boards.BOARDS.items()) if b.codec_stock]
    parts = []
    for b in bs:
        profs = [(h, stockfw.PROFILES[h]) for h in b.codec_stock if h in stockfw.PROFILES]
        files = " or ".join("%s (sha256 %s...)" % (p["name"], h[:8]) for h, p in profs if not stockfw.codec_only(p))
        if files:
            parts.append("the %s stock firmware file %s%s" % (b.name, files, ", from %s" % b.stock_download
                                                               if getattr(b, "stock_download", None) else ""))
        other = sorted({p["file_radio"] for _, p in profs if stockfw.codec_only(p)})
        n = sum(1 for _, p in profs if stockfw.codec_only(p))
        if other and not key:
            parts.append("for the codec only, one of %d %s firmware files" % (n, " or ".join(other)))
    return "; ".join(parts) or "a supported stock firmware file"


def bootloader_steps(board):
    """How to put the radio in its bootloader, in the words of its board.toml ([flash.bootloader] steps)."""
    return " ".join(getattr(board, "bootloader_steps", None) or ["Put the radio in its bootloader."])


class UsageError(Exception):
    pass


# minimal non-invasive reporting for helping the RadioFoundry project track programming failures; opt out with
# --no-reporting or env REPORTING=0
FLASH_LOG_URL = "https://api.radiofoundry.org/v1/flashes"


def _send_in_background(method, url, body):
    """Send in the background; never delays or fails a flash."""
    def go():
        try:
            req = urllib.request.Request(url, json.dumps(body).encode(), {"Content-Type": "application/json"},
                                         method=method)
            urllib.request.urlopen(req, timeout=5, context=relmod._ssl_context()).close()
        except Exception:
            pass
    t = threading.Thread(target=go, daemon=True)
    t.start()
    return t


def flash_started(args, board, man):
    if args.no_reporting or os.environ.get("REPORTING") == "0":
        return None
    fid = str(uuid.uuid4())
    sent = _send_in_background("POST", FLASH_LOG_URL, {
        "id": fid, "tool": "rfoundry", "tool_version": __version__, "task": "install",
        "source": "release" if args.release else "own", "radio": board.id,
        "firmware": str(man.get("version", "")), "variant": str(man.get("variant", "")),
        "features": str(man.get("features", ""))})
    return fid, sent


def flash_finished(started, error=None):
    if not started:
        return
    fid, sent = started
    sent.join(5)	# the start must arrive first
    body = {"result": "success"}
    if error is not None:
        # file paths can hold user names
        msg = re.sub(r"(?:[A-Za-z]:)?[\\/][^\s'\"]+", "<path>", str(error))
        body = {"result": "fail", "reason": ("%s: %s" % (type(error).__name__, msg))[:300]}
    _send_in_background("PATCH", "%s/%s" % (FLASH_LOG_URL, fid), body).join(5)


def say(msg=""):
    print(msg, flush=True)


def warn(msg):
    print("warning: " + msg, file=sys.stderr, flush=True)


def accept_variant(args, board, code):
    """The variant's confirmation (board.toml [hardware] variants confirm), as the web flasher's dialog asks it: true
    to write. --yes accepts it, with the points still printed; with no terminal to ask on, the answer is no"""
    c = board.variant_confirm(code)
    if not c:
        return True
    say("")
    say(c["title"])
    for p in c["points"]:
        say("  - " + p)
    if args.yes:
        say("accepted by --yes: " + c["ack"])
        return True
    say(c["ack"])
    return ask_yes("Accept and install?", default=False)


def ask_yes(question, default=False):
    if not sys.stdin.isatty():
        return default
    try:
        a = input(question + (" [Y/n] " if default else " [y/N] ")).strip().lower()
    except EOFError:
        return default
    return default if not a else a in ("y", "yes")


def pick_board(board_id, what, candidates=None):
    """The board for a command when nothing it was given names one: --board, else the only candidate, else ask on a
    terminal. There is no default radio: flashing the wrong model's image is the one mistake rfoundry must not make."""
    if board_id:
        return boards.get(board_id)
    cands = boards.by() if candidates is None else candidates
    if len(cands) == 1:
        return cands[0]
    ids = ", ".join(b.id for b in cands)
    if not sys.stdin.isatty():
        raise UsageError("%s: which radio? Give --board (%s)" % (what, ids))
    for i, b in enumerate(cands, 1):
        say("  %d  %s (%s)" % (i, b.name, b.id))
    try:
        a = input("%s: which radio? [1-%d] " % (what, len(cands))).strip()
    except EOFError:
        a = ""
    if a.isdigit() and 1 <= int(a) <= len(cands):
        return cands[int(a) - 1]
    try:
        return boards.get(a)
    except KeyError:
        raise UsageError("%s: no radio chosen. Give --board (%s)" % (what, ids))


def parse_options(board, given):
    """--option NAME=VALUE values, checked against the board's build options."""
    out = {}
    for opt in given or []:
        name, _, value = opt.partition("=")
        if board.build_option(name, value) is None:
            raise UsageError("%s has no build option %s=%s (its options: %s)" % (board.name, name, value, ", ".join(
                "%s=%s" % (o["name"], "|".join(v["id"] for v in o["values"])) for o in board.build_options) or "none"))
        out[name] = value
    return out


def resolve_options(args, board, probe, need_all=False):
    """The hardware build options for this radio (the MD-380's band): --option, and the board name a running radio
    reports, which must agree. need_all (choosing a release image): every option must be known, from those two or
    asked on a terminal; a wrong band's image would refuse the radio's own frequencies."""
    opts = parse_options(board, getattr(args, "option", None))
    named = board.options_for_name((probe or {}).get("board") or "") or {}
    for k, v in named.items():
        if opts.get(k, v) != v:
            raise UsageError("the radio reports %s (%s=%s), but --option says %s=%s: refusing"
                             % (probe.get("board"), k, v, k, opts[k]))
        opts[k] = v
    if need_all:
        for o in board.build_options:
            if o["name"] in opts:
                continue
            ids = [v["id"] for v in o["values"]]
            if not sys.stdin.isatty():
                raise UsageError("which %s %s? Give --option %s=%s (%s)" % (board.name, o["title"].lower(), o["name"],
                                                                           "|".join(ids), o["help"]))
            say("%s: %s" % (o["title"], o["help"]))
            for i, v in enumerate(o["values"], 1):
                say("  %d  %s (%s)" % (i, v["title"], v["text"]))
            try:
                a = input("which one? [1-%d] " % len(ids)).strip()
            except EOFError:
                a = ""
            if not (a.isdigit() and 1 <= int(a) <= len(ids)):
                raise UsageError("no %s chosen: give --option %s=%s" % (o["title"].lower(), o["name"], "|".join(ids)))
            opts[o["name"]] = ids[int(a) - 1]
    return opts


def check_options(board, man, opts):
    """Refuse an image built for other hardware than the radio's (its manifest's build_options against opts). A local
    build has no manifest; for_dev_build reads its options from the board name in the image (#941). An option whose
    values share a board name can't be read there: the radio's value (--option, or its board name) is taken as the
    image's, and the user is told so."""
    if not board.build_options or not opts:
        return
    man = man or {}
    if man.get("dev_build"):
        given = {k: v for k, v in opts.items() if k not in man.get("build_options", {})}
        if given:
            say("options  %s: taken as given; the image's board name doesn't say which it was built for"
                % ", ".join("%s=%s" % kv for kv in sorted(given.items())))
        opts = {k: v for k, v in opts.items() if k not in given}
    have = board.full_options(man.get("build_options"))
    for k, v in opts.items():
        if have.get(k) != v:
            raise UsageError("the image is the %s=%s build, the radio needs %s=%s: refusing" % (k, have.get(k), k, v))


def stock_board(stock, board_id):
    """The board a stock file or flash readout is for (its codec profile), checked against --board when both are
    given."""
    try:
        prof = stock_codec(stock, None)[0] if not stockfw.is_container(stock) else stockfw.find_profile(
            stock, board=boards.get(board_id).id if board_id else None)
    except (stockfw.StockError, UsageError):
        return pick_board(board_id, "an unknown stock file")
    board = boards.get(prof["board"])
    if board_id and boards.get(board_id).id != board.id:
        raise UsageError("the stock file is %s firmware, but --board says %s: refusing"
                         % (board.name, boards.get(board_id).name))
    return board


# ---------------------------------------------------------------------------------------------------------------
# inputs: image + manifest, key, stock file

def load_image(args, board_hint):
    """Returns (board, manifest, application image bytes, merged): merged is (stock profile, codec segments) for an
    image with the codec merged in (rfoundry merge, or a build with the stock file in codecs/), else None."""
    if args.release:
        if args.image:
            raise UsageError("give an image file or --release, not both")
        board = pick_board(board_hint, "--release")
        probe = get_probe(args, log=lambda *a: None) if board.build_options else None
        opts = resolve_options(args, board, probe, need_all=True)
        img_path, man_path = relmod.fetch(board.image_id(opts), args.release, args.repo, log=say)
    elif args.image:
        img_path = args.image
        man_path = args.manifest or os.path.splitext(img_path)[0] + ".json"
    else:
        raise UsageError("which firmware? Give an image file (with its .json manifest next to it) or --release "
                         "VERSION (or --release latest)")
    with open(os.path.expanduser(img_path), "rb") as f:
        image = f.read()
    if image.startswith(stockfw.MAGIC):
        raise UsageError("%s is an official Baofeng/TYT firmware file, not a RadioFoundry image. Use it with "
                         "--stock to provide the codec" % img_path)
    if os.path.exists(man_path):
        m = mf.load(man_path)
        board = mf.verify(m, image, board_hint)
        say("image    %s: %s %s (git %s), %d bytes, SHA-256 verified against %s"
            % (os.path.basename(img_path), board.name, m.get("version"), m.get("git"), len(image),
               os.path.basename(man_path)))
        return board, m, image, None
    hint = boards.get(board_hint) if board_hint else None
    if hint is not None and hint.family == "anytone-update":
        # a local build: rfoundry_<board>.bin
        m = mf.for_dev_build(hint, image)
        mf.verify(m, image, hint.id)
        say("image    %s: a local %s build, %d bytes" % (os.path.basename(img_path), hint.name, len(image)))
        return hint, m, image, None
    if hint is not None and hint.family == "serial-loader":
        # a local HR_C7000 build: rfoundry_<board>.bin, or the build's _codec.bin with the codec slot merged in
        app, slot = serialflash.split_slot(hint, image)
        m = mf.for_dev_build(hint, app)
        mf.verify(m, app, hint.id)
        say("image    %s: a local %s build, application %d bytes%s" % (
            os.path.basename(img_path), hint.name, len(app), ", codec slot merged in (%d bytes)" % len(slot)
            if slot else ""))
        return hint, m, app, slot
    try:
        merged = stockfw.split_merged(image)
    except stockfw.StockError as e:
        raise UsageError("%s: %s" % (img_path, e))
    if merged:
        app, prof, codec = merged
        board = boards.get(prof["board"])
        if board_hint and boards.get(board_hint).id != board.id:
            raise UsageError("%s holds the %s codec, but --board says %s: refusing"
                             % (img_path, board.name, boards.get(board_hint).name))
        m = mf.for_dev_build(board, app)
        mf.verify(m, app, board.id)
        say("image    %s: a %s image with the codec merged in (%s, every window verified by SHA-256), "
            "application %d bytes" % (os.path.basename(img_path), board.name, prof["codec_profile"], len(app)))
        return board, m, app, (prof, codec)
    if not board_hint:
        raise UsageError("no manifest %s next to the image. Release images come with one; for a local build say "
                         "which radio it is for with --board (%s)" % (man_path, ", ".join(sorted(boards.BOARDS))))
    board = boards.get(board_hint)
    m = mf.for_dev_build(board, image)
    mf.verify(m, image, board.id)
    warn("no manifest: treating %s as a local %s build (nothing to verify it against)" % (img_path, board.name))
    return board, m, image, None


STAMP_WHY = {"given": "--model", "running": "the model the radio reports now, kept",
             "identity": "the update mode's identity names it", "default": "the %s's own; --model names another"}


def stamp_image(args, board, man, image, running=None, identity=None):
    """The image with the radio's model in its image stamp (docs/spec/image-stamp.md), patched after the manifest check.
    running: VERSION model= of the RadioFoundry the install replaces; identity: the update mode's identity
    answer. A board with no look models, and an image without a stamp record, are written as they are."""
    try:
        given = stampmod.model_arg(board.stamp, getattr(args, "model", None))
        model, why = stampmod.choose(board.stamp, given, running, identity)
        if model is None:
            return image
        if stampmod.find(image, man) is None and why != "given":
            say("stamp    the image has no image stamp (a build from before it): the radio shows %s" % board.name)
            return image
        out = stampmod.patch(image, model, man)
    except stampmod.StampError as e:
        raise UsageError(str(e))
    say("stamp    model %s (%s)" % (model, STAMP_WHY[why] % board.name if why == "default" else STAMP_WHY[why]))
    return out


def stock_codec(stock, key, board=None):
    """(profile, segments as the merge writes them) from a stock file (decrypted with key) or from a readout of the
    radio's internal flash while it ran its stock firmware (stub/f4stub.py --progmem FILE; no key needed). board: the
    radio's id, to refuse another radio's stock file by name."""
    if stockfw.is_container(stock):
        try:
            return stockfw.extract(stock, key, board=board)
        except stockfw.StockError as e:
            raise UsageError(str(e))
    if stockfw.no_codec(stock):
        raise UsageError(stockfw.no_codec(stock))
    got = stockfw.from_plain(stock) or stockfw.from_flash(stock)
    if got is None:
        raise UsageError("neither a supported stock firmware file nor a flash readout (from 0x%08X) that holds a "
                         "supported codec; supported: %s" % (stockfw.FLASH_BASE, stock_hint()))
    return got


def load_stock(args):
    if not args.stock:
        return None
    if args.simulate and args.stock == "synthetic":
        return "synthetic"
    with open(os.path.expanduser(args.stock), "rb") as f:
        return f.read()


def get_key(args, board, stock, sim_key=None):
    """The bootloader key: --key FILE, else derived from the stock file, else the saved key, else read from the radio
    if it runs RadioFoundry."""
    if sim_key is not None:
        return sim_key
    if args.key:
        return dfumod.load_key(args.key, board)
    prof = None
    if isinstance(stock, bytes):
        sha = stockfw.sha256(stock)
        prof = stockfw.PROFILES.get(stockfw.profile_key(sha, board.id)) or stockfw.PROFILES.get(sha)
    if prof is not None and stockfw.codec_only(prof):
        # another radio's file that gives this radio's codec: the key comes from elsewhere
        say("key      %s" % stockfw.codec_only(prof))
    elif isinstance(stock, bytes) and stockfw.is_container(stock):
        # another radio's file is refused by name: deriving this radio's key from it could only fail as "could not
        # derive the key"
        if prof is not None and prof["board"] != board.id:
            raise UsageError("%s is a firmware file for the %s, not the %s"
                             % (prof["name"], boards.get(prof["board"]).name, board.name))
        say("key      deriving the %s bootloader key from the stock file" % board.name)
        try:
            return dfumod.check_key(stockfw.derive_key(stock, board.key_sha256), board)
        except stockfw.StockError as e:
            raise UsageError(str(e))
    saved = state.key_path(board.id)
    if os.path.exists(saved):
        say("key      %s" % saved)
        return dfumod.load_key(saved, board)
    if not args.simulate:
        key = bootkey.from_radio(board, args.port)
        if key:
            say("key      read from the radio's bootloader (RadioFoundry, debug link)")
            return dfumod.check_key(key, board)
    raise UsageError("the %s bootloader needs its 1024-byte key. Start the radio with RadioFoundry and connect it (rfoundry reads "
                     "the key from it), or give --stock with %s (rfoundry derives the key from it), or --key FILE, or "
                     "save it once with: rfoundry key --stock FILE --save"
                     % (board.name, stock_hint(board, key=True)))


class Saved(tuple):
    """A codec copy for this install, (profile, segments) with where it came from: origin "radio" (read back from the
    connected radio now) or "saved" (a copy saved on this computer earlier), path (the file it is saved in) and uid
    (the chip UID of the radio it came from, None when unknown)."""

    def __new__(cls, prof, parts, origin, path=None, uid=None):
        t = tuple.__new__(cls, (prof, parts))
        t.origin, t.path, t.uid = origin, path, uid
        return t


def get_saved_codec(args, board, probe, move=False):
    """The codec read back from the radio, or the copy saved from it earlier (codecsave.py), as a Saved, or None. A
    radio running RadioFoundry with this codec hands over a copy: before every update where an update erases it, once
    on the other boards. A radio whose codec is where an earlier release put it (board.codec_former) is always read
    first, before anything is erased: this release's application uses that flash, and the copy is what the codec is
    written from where it goes now. A copy saved earlier is used only where the radio can't be read: an update that
    stopped halfway, a radio back on stock firmware or in its bootloader. Where the probe gives the radio's chip UID,
    only a copy saved from that radio is used for a move (codecsave.find). move: the codec moves for another reason
    (the stub route found a window in the application's flash), handled as a former layout. The copy is never
    deleted."""
    codec = probe.get("codec") if probe else None
    uid = probe.get("uid") if probe else None
    live = bool(probe) and "age_s" not in probe		# answered now, not remembered (state.recent_probe)
    current = bool(probe) and board.codec_present(codec)
    former = move or (codec is not None and codec in board.codec_former)
    saved = codecsave.find(board, uid=uid, strict=former)
    if (current or former) and live and not args.no_probe and (former or not board.keep_codec_supported or saved is None):
        say("codec    reading it back from the radio over the debug link (a read, nothing is written to the radio); "
            "this can take a few minutes")
        progress, finish = _read_progress()
        try:
            got = codecsave.from_radio(board, args.port or probe.get("port"), progress=progress, uid=uid)
        finally:
            finish()
        if got:
            try:
                p = codecsave.save(board, got[1], uid=uid)
                kept = codecsave.find(board, uid=uid, strict=True) if former else True
            except OSError as e:
                p, kept = None, False
                warn("the codec copy could not be saved on this computer: %s" % e)
            if former and (not kept or (kept.prof, kept.parts) != tuple(got)):
                # a move cut short is finished from this copy: one that isn't on disk, intact, can't be used for it
                raise UsageError("the codec was read back from the radio, but the copy could not be saved on this "
                                 "computer (%s), and a move that stops halfway is finished from it: nothing was "
                                 "written. Free the folder, or flash with --stock FILE (%s)"
                                 % (p or codecsave.path(board, uid=uid), stock_hint(board)))
            say("codec    read back from the radio (debug link) and checked; saved in %s" % p)
            return Saved(got[0], got[1], "radio", p, uid)
        if former:
            warn("the codec could not be read back from the radio (codec=%s)" % codec)
    if saved is None:
        if former and uid and codecsave.copies(board):
            warn("the codec copies saved on this computer are from another radio (or from an earlier rfoundry, which "
                 "didn't note the radio): not used for this one")
        return None
    if not (current and board.keep_codec_supported):
        whose = ("saved from this radio" if uid and saved.uid == uid else
                 "saved by an earlier rfoundry, which didn't note the radio" if saved.uid is None else
                 "saved from the radio with chip UID %s" % saved.uid)
        say("codec    the copy %s, checked: %s" % (whose, saved.path))
    return Saved(saved.prof, saved.parts, "saved", saved.path, saved.uid)


def codec_from_source(args, board, d, saved, stock, merged=None, sim_key=None):
    """(profile, segments as the merge writes them) for a merge decision d: from the codec read back or saved (d.source
    "saved"), else from the stock file (--stock), else from the codec merged into the image. A stock file is checked
    to give this board's codec, and says how it was checked. Used by both routes. Returns (profile, segments, key):
    key is the bootloader key when a stock container had to be decrypted, else None"""
    if d.source == "saved":
        return saved[0], codecsave.segments(saved[0], saved[1]), None
    if stock is None and merged:
        return merged[0], merged[1], None
    key = None
    if stock == "synthetic":
        stock_bytes, profiles, _, _ = stockfw.build_synthetic_stock(sim_key, random.Random(7),
                                                                    stockfw.profile_for_board(board.id))
        prof, csegs = stockfw.extract(stock_bytes, sim_key, profiles)
        return prof, stockfw.codec_segments(prof, csegs), None
    if stockfw.is_container(stock):
        key = get_key(args, board, stock, sim_key)
    prof, csegs = stock_codec(stock, key, board.id)
    if prof["board"] != board.id or prof["codec_profile"] != board.codec.id:
        raise UsageError("the stock file holds the %s codec %s, the image expects the %s codec %s"
                         % (prof["board"], prof["codec_profile"], board.id, board.codec.id))
    if stockfw.is_container(stock):
        say("stock    %s verified (SHA-256), codec windows decrypted and checked" % prof["name"])
    else:
        say("stock    a flash readout of a radio with %s: codec windows found and checked (SHA-256)"
            % stockfw.layout_name(prof))
    return prof, stockfw.codec_segments(prof, csegs), key


# ---------------------------------------------------------------------------------------------------------------
# the codec decision

class Decision:
    def __init__(self, mode, why, risk=None, expect_codec=True, source="stock", moves=False):
        self.mode = mode
        self.why = why
        self.risk = risk
        self.expect_codec = expect_codec
        self.source = source		# a merge's codec: "stock" (the stock file) or "saved" (read back from the radio)
        self.moves = moves		# a merge that moves the codec out of a former layout (board.codec_former)


def decide_codec(board, manifest, requested, have_stock, probe, stock_installed, ask=None, have_saved=False,
                 runs_stock=False):
    """Pick keep or merge (docs/dev/release.md "Codec handling"). probe: a debug-link probe of the radio (this run or
    remembered), or None. stock_installed: what the user says the radio runs ("V02.06 CSV"), or None. runs_stock: the
    radio runs its stock firmware, version known or not (implied by stock_installed; the web flasher's "Original
    firmware" without a version). ask: a yes/no
    callable for the interactive question, or None (non-interactive). have_saved: the codec read back from this radio
    (codecsave.py), used where an update can't keep it or the radio's codec can't be checked, before the stock file.
    Raises UsageError when neither is safe."""
    profile = (manifest.get("codec") or {}).get("profile") or board.codec.id
    merge_hint = "flash with --stock FILE to write the codec from your stock firmware (%s)" % stock_hint(board)
    if requested == planmod.MERGE:
        if not have_stock:
            raise UsageError("--codec merge needs --stock: " + stock_hint(board))
        return Decision(planmod.MERGE, "asked for: the codec is written from your stock file")
    if not board.keep_codec_supported:
        if have_saved:
            return Decision(planmod.MERGE, "on the %s, RadioFoundry's firmware shares a flash sector with the codec, so every "
                            "update erases part of it; the copy read back from the radio is written again"
                            % board.name, source="saved")
        if have_stock:
            return Decision(planmod.MERGE, "on the %s, RadioFoundry's firmware shares a flash sector with the codec, so every "
                            "update erases part of it; it is written again from your stock file" % board.name)
        raise UsageError("on the %s, RadioFoundry's firmware shares a flash sector with the codec, so every update erases part "
                         "of it; start the radio with RadioFoundry and connect it (rfoundry reads the codec back and saves a "
                         "copy), or %s" % (board.name, merge_hint))
    if probe:
        pb = boards.from_debuglink_name(probe.get("board") or "")
        if pb is None or pb.id != board.id:
            raise UsageError("the radio reported board %r over its debug link, but this image is for the %s: refusing"
                             % (probe.get("board"), board.name))
        codec = probe.get("codec")
        if codec == profile or board.codec_present(codec):
            return Decision(planmod.KEEP, "RadioFoundry on the radio checked its codec (%s: where it is and every window's CRC) "
                            "and the codec sectors are left alone" % codec)
        if codec in board.codec_former and requested != planmod.KEEP:
            # the codec is where an earlier release put it, partly in flash this release's application uses: it moves.
            # The copy was read back and saved before this (get_saved_codec), so an install that stops at any step
            # is finished by running it again
            moved = ("the radio's codec is where earlier releases kept it (%s), in flash this release's firmware "
                     "uses, so it moves to where this release keeps it" % codec)
            if have_saved:
                return Decision(planmod.MERGE, moved + ": written from the codec copy",
                                source="saved", moves=True)
            if have_stock:
                return Decision(planmod.MERGE, moved + ": written from your stock file", moves=True)
            raise UsageError(moved + ", and it could not be read back from the radio: nothing was written. Start the "
                             "radio with RadioFoundry and connect it (rfoundry reads the codec back and saves a copy), "
                             "or %s" % merge_hint)
        if codec is None:
            what = "firmware too old to report its codec"
        else:
            what = "codec=%s" % codec
        if have_saved and requested != planmod.KEEP:
            return Decision(planmod.MERGE, "the radio has no codec to keep (%s), so the copy saved from it earlier is "
                            "written" % what, source="saved")
        if have_stock and requested != planmod.KEEP:
            return Decision(planmod.MERGE, "the radio has no codec to keep (%s), so it is written from your stock "
                            "file" % what)
        if requested == planmod.KEEP:
            return Decision(planmod.KEEP, "asked for, although the radio reported %s" % what,
                            risk="DMR voice will stay off (FM works) until you flash with --stock", expect_codec=False)
        raise UsageError("the radio reported %s: there is no matching codec in it to keep; %s" % (what, merge_hint))
    if have_saved and requested != planmod.KEEP:
        return Decision(planmod.MERGE, "the radio's codec can't be checked, so the copy saved from it earlier is "
                        "written", source="saved")
    if (runs_stock or stock_installed) and requested == planmod.KEEP and not board.codec.installed:
        # no stock version holds the codec where RadioFoundry keeps it: keeping it means keeping none
        return Decision(planmod.KEEP, "asked for, although no stock firmware of the %s holds the codec where "
                        "RadioFoundry keeps it" % board.name,
                        risk="DMR voice will stay off (FM works) until you flash with --stock", expect_codec=False)
    if stock_installed:
        norm = stock_installed.upper().replace("-", " ").replace("_", " ")
        if any(norm == v.upper() for v in board.codec.installed):
            return Decision(planmod.KEEP, "you said the radio runs stock %s, which holds this codec at the right "
                            "addresses" % stock_installed,
                            risk="if the radio runs anything else, DMR voice stays off (FM works); the firmware checks "
                                 "the codec before it uses it, and flashing again with --stock fixes it")
        if have_stock:
            return Decision(planmod.MERGE, "stock %s keeps its codec at other addresses, so it is written from your "
                            "stock file" % stock_installed)
        if not board.codec.installed:
            raise UsageError("no stock firmware leaves the codec where RadioFoundry keeps it on the %s (stock %s holds its code "
                             "in flash RadioFoundry's application uses); %s" % (board.name, stock_installed, merge_hint))
        raise UsageError("stock %s keeps its codec at other addresses than %s; %s"
                         % (stock_installed, ", ".join(board.codec.installed), merge_hint))
    if have_stock and requested != planmod.KEEP:
        return Decision(planmod.MERGE, "the radio's codec is unknown, so it is written from your stock file")
    risk = ("if the radio doesn't hold that codec, DMR voice stays off (FM works) until you flash again with --stock; "
            "the firmware checks the codec before using it, so nothing worse happens")
    if requested == planmod.KEEP:
        return Decision(planmod.KEEP, "asked for; the radio's codec could not be checked", risk=risk)
    if ask is not None and board.codec.installed:
        say("")
        say("rfoundry can keep the codec that is already in the radio instead of writing one, if the radio holds")
        say("the right one: it is running Baofeng's stock firmware %s, or RadioFoundry with working DMR voice."
            % " or ".join(board.codec.installed))
        say("(Start the radio normally with RadioFoundry and run 'rfoundry probe' first to have it checked instead.)")
        if ask("Is the radio running stock %s (or RadioFoundry with DMR voice working)?" % " or ".join(board.codec.installed)):
            return Decision(planmod.KEEP, "you confirmed the radio holds the codec", risk=risk)
    if not board.codec.installed:	# no stock firmware holds it where RadioFoundry does: only RadioFoundry's own check can tell
        raise UsageError("rfoundry can't tell whether the radio holds the codec where this firmware keeps it. Either "
                         "start the radio with RadioFoundry and run 'rfoundry probe' first, or %s" % merge_hint)
    raise UsageError("rfoundry can't tell whether the radio holds the codec. Either start the radio with RadioFoundry and run "
                     "'rfoundry probe' first, or say --stock-installed \"%s\" if it runs that stock firmware, or %s"
                     % (board.codec.installed[0], merge_hint))


# ---------------------------------------------------------------------------------------------------------------
# radio discovery

def get_probe(args, log=say):
    """A probe of the running radio: now over the debug link, else a recent remembered one."""
    if args.no_probe:
        return None
    p = debuglink.probe(args.port)
    if p:
        state.remember_probe(p)
        log("radio    RadioFoundry running on %s: board %s, git %s, codec %s" % (p["port"], p["board"], p["git"], p["codec"]))
        return p
    p = state.recent_probe()
    if p:
        log("radio    remembered from %d min ago: board %s, git %s, codec %s (rfoundry probe refreshes it)"
            % (p["age_s"] // 60, p.get("board"), p.get("git"), p.get("codec")))
    return p


def _usb_where(dev):
    return (getattr(dev, "bus", None), getattr(dev, "address", None))


def wait_for_dfu(usb, board, wait_s, log=say, gone=None):
    """The bootloader's device. gone: a device with the same USB IDs that is not the bootloader (the original firmware
    running normally, learn_original_version): it is passed over until the radio comes back as another device."""
    def find():
        return [d for d in dfumod.find(usb, board) if gone is None or _usb_where(d) != _usb_where(gone)]
    devs = find()
    if not devs and wait_s > 0:
        log("")
        log("Put the %s in its bootloader now: %s" % (board.name, bootloader_steps(board)))
        log("Waiting up to %d s..." % wait_s)
        end = time.monotonic() + wait_s
        while not devs and time.monotonic() < end:
            time.sleep(0.5)
            devs = find()
    if not devs:
        win = "\n" + dfumod.WINDOWS_DRIVER_STEPS if sys.platform == "win32" else ""
        raise UsageError("no radio bootloader found (USB %04X:%04X). Check that the cable carries data and that the "
                         "radio is in its bootloader: %s%s" % (board.dfu_ids + (bootloader_steps(board), win)))
    if len(devs) > 1:
        raise UsageError("%d bootloaders found; connect only one radio" % len(devs))
    return devs[0]


def learn_original_version(args, usb, board, log=say, ask=None, sleep=time.sleep):
    """A board with [flash.original_version]: before the bootloader, read the version the radio's original firmware
    reports (origversion.py) and the hardware option choice it settles. Returns {"version", "choice", "dev"} (choice None
    for a version the board doesn't list; dev: the device that answered, which isn't the bootloader), or None: nothing
    declared, skipped, or no version (a radio already in its bootloader, say), which the radio settles itself."""
    spec = board.original_version
    if not spec or getattr(args, "no_version_read", False):
        return None
    what = spec["hwopt"].lower()
    devs = dfumod.find(usb, board)
    if not devs and ask and ask("Read the radio's firmware version first, so RadioFoundry knows its %s? Connect the "
                                "radio switched on normally (not in its bootloader)" % what, default=True):
        log("Waiting up to %d s for the radio..." % args.wait)
        end = time.monotonic() + args.wait
        while not devs and time.monotonic() < end:
            sleep(0.5)
            devs = dfumod.find(usb, board)
    if len(devs) != 1:
        return None
    dev = devs[0]
    try:
        fp = dfumod.fingerprint(usb, dev)
    except dfumod.DfuError as e:
        log("version  not read: %s" % str(e).splitlines()[0])
        return None
    # the strings tell the original firmware from the bootloader before anything is sent
    if not origversion.runs_original(spec, fp["interfaces"]):
        log("version  the radio is not running its original firmware (in its bootloader already?): the %s is not "
            "read from here" % what)
        return None
    try:
        intf = dfumod.open_device(usb, dev)
    except dfumod.DfuError as e:
        log("version  not read: %s" % str(e).splitlines()[0])
        return None
    try:
        kind, v = origversion.read_dfu_info(dev, intf, log=lambda m: log("         " + m))
    finally:
        dfumod.release(usb, dev)
    if kind == origversion.BOOTLOADER:
        log("version  the radio is in its bootloader already: the %s is not read from here" % what)
        return None
    if v is None:
        log("version  no original firmware version from the radio")
        return None
    choice = origversion.choice_for(spec, v)
    if choice is None:
        log("version  original firmware %s: not a version rfoundry knows the %s of; the radio settles it itself"
            % (v, what))
    else:
        log("version  original firmware %s: %s %s (stored once RadioFoundry runs)" % (v, what, choice))
    return {"version": v, "choice": choice, "dev": dev}


def learned_hint(board, learned):
    """How to set a learned choice by hand, when rfoundry couldn't store it."""
    return ("set %s to %s on the radio: Settings > Advanced > Hardware" % (board.original_version["hwopt"],
                                                                            learned["choice"]))


def store_learned(port, board, learned, log=say, link_fn=None):
    """After RadioFoundry's first start: store the choice the original firmware's version settled, unless the radio
    already holds one. A different stored choice is reported and kept: a person set it."""
    if not learned or not learned.get("choice"):
        return
    name, choice = board.original_version["hwopt"], learned["choice"]
    try:
        link = (link_fn or debuglink.Link)(port)
    except Exception as e:
        warn("could not open %s to store the %s (%s): %s" % (port, name.lower(), e, learned_hint(board, learned)))
        return
    try:
        opts = link.hwopts()
        action, i, c, held = origversion.hwopt_action(opts, name, choice)
        if action == "store":
            link.hwopt_set(i, c)
            # the radio says whether a restart is still due (none when it already runs that choice)
            restart = link.hwopts()[i].get("state") == "restart"
            log("stored   %s %s, from original firmware %s%s" % (name.lower(), choice, learned["version"],
                "; it applies from the next start: switch the radio off and on" if restart else ""))
        elif action == "same":
            log("ok       the radio already holds %s %s" % (name.lower(), choice))
        elif action == "mismatch":
            warn("the radio holds %s %s, but its original firmware %s says %s. Left as it is: if %s is wrong, change "
                 "it on the radio (Settings > Advanced > Hardware)" % (name.lower(), held, learned["version"], choice,
                                                                     held))
        else:
            log("note     this RadioFoundry build has no %s %s: nothing stored" % (name.lower(), choice))
    except (debuglink.LinkError, OSError) as e:
        warn("could not store the %s (%s): %s" % (name.lower(), e, learned_hint(board, learned)))
    finally:
        link.close()


def ask_choice(name, choices, versions):
    """On a terminal: which choice of the hardware option `name` (an index), or None."""
    if not sys.stdin.isatty():
        return None
    say("")
    for i, c in enumerate(choices):
        say("  %d  %s%s" % (i + 1, c, ("   (original firmware %s)" % ", ".join(m + ".xx" for m in versions[i]))
                                     if versions[i] else ""))
    while True:
        try:
            a = input("%s (1-%d, Enter to set it on the radio later): " % (name, len(choices))).strip()
        except EOFError:
            return None
        if not a:
            return None
        if a.isdigit() and 1 <= int(a) <= len(choices):
            return int(a) - 1


def hwopt_prompt(port, board, log=say, choose=ask_choice, link_fn=None):
    """After the install: a hardware option the radio still needs from a person (it can't detect it and the install
    didn't learn it) is asked for on a terminal, else said plainly with where to set it on the radio. A restart still
    due is said too. The radio won't transmit until either is done."""
    try:
        link = (link_fn or debuglink.Link)(port)
    except Exception:
        return
    try:
        p = origversion.pending_hwopt(link.hwopts())
        if p is None:
            return
        i, o = p
        if o["state"] == "restart":
            warn("switch the radio off and on: its %s applies from the next start. It won't transmit until then"
                 % o["name"].lower())
            return
        spec = board.original_version if board.original_version and board.original_version.get("hwopt") == o["name"] \
            else None
        warn("the radio can't detect its %s and won't transmit until it knows it (receiving works). Not sure? Pick "
             "the first; if the radio then hears nothing on a channel it should hear, pick another" % o["name"].lower())
        while True:
            c = choose(o["name"], o["choices"], [origversion.majors_for(spec, x) for x in o["choices"]])
            if c is None:
                warn("set it on the radio: Settings > Advanced > Hardware > %s. The home screen reminds you until "
                     "then" % o["name"])
                return
            try:
                link.hwopt_set(i, c)
            except debuglink.LinkError as e:
                warn("the radio refused %s %s (%s): it doesn't match what the radio found on its board. Pick another"
                     % (o["name"].lower(), o["choices"][c], e))
                continue
            if link.hwopts()[i].get("state") == "restart":
                log("stored   %s %s: switch the radio off and on, it applies from the next start"
                    % (o["name"].lower(), o["choices"][c]))
            else:
                log("stored   %s %s: the radio is ready to transmit" % (o["name"].lower(), o["choices"][c]))
            return
    except (debuglink.LinkError, OSError) as e:
        warn("could not read the radio's hardware options (%s): check Settings > Advanced > Hardware on the radio" % e)
    finally:
        link.close()


def check_bootloader(usb, dev, board, log=say):
    fp = dfumod.fingerprint(usb, dev)
    log("found    bootloader: %r, product %r, serial %r" % (fp["string1"], fp["product"], fp["serial"]))
    for i in fp["interfaces"]:
        log("         layout %r" % i)
    if board.dfu_string1 and board.dfu_string1.split()[0] not in (fp["string1"] or ""):
        raise UsageError("this is not the radio's own bootloader (string 1 is %r, expected %r). ST's ROM bootloader "
                         "would write the encrypted image as is: refusing" % (fp["string1"], board.dfu_string1))
    if board.original_version and origversion.runs_original(board.original_version, fp["interfaces"]):
        raise UsageError("the radio is running its original firmware, not its bootloader (the same USB IDs): put it "
                         "in its bootloader (%s) and run the same command" % bootloader_steps(board))
    if dfumod.normal_mode(fp["interfaces"], board):
        raise UsageError("the radio is switched on normally, not in its bootloader (its layout reads %r). Writing "
                         "through it could erase the bootloader: refusing. Switch it off, put it in its bootloader "
                         "(%s) and try again" % (fp["interfaces"][0], bootloader_steps(board)))
    return fp


# ---------------------------------------------------------------------------------------------------------------
# commands

def cmd_flash(args):
    sim = args.simulate
    probe = None
    sim_key = None
    if sim:
        say("SIMULATION: a fake radio in state %r, nothing is sent to any device" % sim)
        from . import fakedfu
        sim_key = fakedfu.synthetic_key()
    board, man, image, merged = load_image(args, args.board)
    if board.family == "serial-loader":
        return cmd_flash_serial(args, board, man, image, merged)
    if board.family == "anytone-update":
        return cmd_flash_anytone(args, board, man, image)
    if board.family == "serial-iap":
        raise UsageError("%s is installed with the web flasher or stub/stubtool.py, not with rfoundry" % board.name)
    if board.family == "usb-ymodem":
        if args.route == serialflash.STUB:	# a radio running RadioFoundry with stub entry: no update mode needed
            return cmd_flash_stub(args, board, image, merged)
        return cmd_flash_ymodem(args, board, man, image, merged)
    if args.skip_firmware_check:
        raise UsageError("--skip-firmware-check is for the radios installed through the vendor USB update mode")
    if args.route == serialflash.STUB:
        return cmd_flash_stub(args, board, image, merged)
    if args.route != serialflash.AUTO:
        raise UsageError("--route is for the radios flashed over a programming cable (DM-1801 Pro, DM-32UV) and "
                         "--route stub (radios running RadioFoundry with stub entry)")
    stock = load_stock(args)
    if merged and stock is not None:
        say("stock    the image carries the codec, so the stock file only gives the bootloader key")

    # the codec: what the radio says, what the user says
    if sim:
        name = board.debuglink_names[0]
        probe = {"rfoundry-codec": {"board": name, "git": "00000000", "codec": board.codec.id, "port": "sim"},
                 "rfoundry-nocodec": {"board": name, "git": "00000000", "codec": "absent", "port": "sim"}}.get(sim)
        if probe:
            say("radio    (simulated) RadioFoundry running: codec %s" % probe["codec"])
    else:
        probe = get_probe(args)
    if probe and not args.board:
        pb = boards.from_debuglink_name(probe.get("board") or "")
        if pb and pb.id != board.id:
            raise UsageError("the radio is a %s, the image is for the %s: refusing" % (pb.name, board.name))
    check_options(board, man, resolve_options(args, board, probe))
    interactive = None if (args.yes or args.dry_run) else ask_yes
    saved = None
    if not merged and not sim:
        saved = get_saved_codec(args, board, probe)
    if merged and args.codec != planmod.KEEP:
        d = Decision(planmod.MERGE, "the image carries the codec (%s), so it is written from the image"
                     % merged[0]["codec_profile"],
                     moves=bool(probe) and probe.get("codec") in board.codec_former)
    else:
        d = decide_codec(board, man, args.codec, stock is not None, probe, args.stock_installed, interactive,
                         have_saved=saved is not None)
    say("codec    %s: %s" % (d.mode.upper(), d.why))
    if d.risk:
        warn(d.risk)

    codec_segs = []
    codec_prof = None	# the stock profile whose layout the merge writes
    key = None
    if d.mode == planmod.MERGE:
        codec_prof, codec_segs, key = codec_from_source(args, board, d, saved, None if merged else stock, merged,
                                                        sim_key)

    image = stamp_image(args, board, man, image, running=(probe or {}).get("model"))
    p = planmod.make_plan(board, mf.segments(man, image), d.mode, codec_segs,
                          board.merge_windows(codec_prof) if codec_segs else None, vector_last=d.moves)
    say("")
    say("plan:")
    for line in p.describe():
        say("  " + line)
    say("")
    if args.dry_run:
        say("dry run: nothing was erased or written")
        return 0

    if key is None:
        key = get_key(args, board, stock if isinstance(stock, bytes) else None, sim_key)
    if board.family != "usb-dfu":
        raise UsageError("flashing the %s isn't supported by rfoundry yet" % board.name)

    learned = None
    if sim:
        if sim == "stock":	# the original firmware answers the version read before the radio enters its bootloader
            learned = learn_original_version(args, fakedfu.FakeUsb([fakedfu.FakeOriginalFirmware(board)]), board)
        flash = fakedfu.stock_flash(board, random.Random(3), [] if sim == "blank" else
                                    [(a, stockfw.random_bytes(random.Random(a), n))
                                     for a, n in board.codec.windows])
        dev = fakedfu.FakeUsbDevice(board, key, flash)
        usb = fakedfu.FakeUsb([dev])
        before = bytes(dev.flash)
    else:
        usb = dfumod.import_usb()
        # a radio already running RadioFoundry has no original firmware to ask
        if not probe:
            learned = learn_original_version(args, usb, board, ask=interactive)
        dev = wait_for_dfu(usb, board, args.wait, gone=learned["dev"] if learned else None)
    check_bootloader(usb, dev, board)
    if not args.yes and not sim and not ask_yes("Erase and write %d sector(s) now?" % len(p.erase), default=True):
        say("nothing done")
        return 1
    intf = dfumod.open_device(usb, dev)
    started = None if sim else flash_started(args, board, man)

    tty = sys.stdout.isatty()

    def progress(done, total):
        pct = done * 100 // total
        if tty:
            sys.stdout.write("\rwriting  %d/%d blocks (%d%%)" % (done, total, pct))
            if done == total:
                sys.stdout.write("\n")
        elif done == total or pct // 25 != (done - 1) * 100 // total // 25:
            sys.stdout.write("writing  %d/%d blocks (%d%%)\n" % (done, total, pct))
        sys.stdout.flush()

    try:
        dfumod.Dfu(dev, intf, log=lambda m: say("         " + m), sleep=(lambda s: None) if sim else time.sleep) \
            .run(p, key, progress)
    except BaseException as e:
        flash_finished(started, e)
        if isinstance(e, dfumod.DfuError) or not isinstance(e, Exception):
            raise
        raise dfumod.DfuError("USB error while flashing: %s. The bootloader is never erased: put the radio in its "
                              "bootloader again (%s) and run the same command" % (e, bootloader_steps(board)))
    finally:
        dfumod.release(usb, dev)
    flash_finished(started)
    if not sim:
        state.forget_probe()
    say("done     the radio restarts into RadioFoundry %s" % man.get("version"))

    if sim:
        if learned and learned["choice"]:
            say("radio    (simulated) after the first start rfoundry stores %s %s over the debug link"
                % (board.original_version["hwopt"].lower(), learned["choice"]))
        return report_simulation(board, p, dev, before, d)
    if args.no_verify:
        if learned and learned["choice"]:
            say("note     " + learned_hint(board, learned))
        return 0
    return verify_after(args, board, man, d, learned=learned)


def _progress(unit):
    tty = sys.stdout.isatty()

    def progress(done, total):
        if not total:
            return
        pct = done * 100 // total
        if tty:
            sys.stdout.write("\rwriting  %d/%d %s (%d%%)" % (done, total, unit, pct))
            if done == total:
                sys.stdout.write("\n")
        elif done == total or pct // 25 != (done - 1) * 100 // total // 25:
            sys.stdout.write("writing  %d/%d %s (%d%%)\n" % (done, total, unit, pct))
        sys.stdout.flush()
    return progress


def _in_app(board, windows):
    """The windows (addr, length) that lie in the application's flash"""
    lo, hi = board.app_region
    return [(a, n) for a, n in windows or () if a < hi and a + n > lo]


def stub_codec_move(args, board, image, merged=None):
    """(image, source) for the stub route: the image as it is and source None, unless the radio's codec lies in flash
    this build uses: it is where an earlier release put it (board.codec_former), or the descriptor in the radio's flash
    names a window in the application's flash. Then the codec is merged into the image, so the stub writes it where it
    goes now in the same install, and source says where it came from: a Saved (read back now, or saved earlier) or
    "stock" (--stock) or "image" (the codec merged into the image). The stub erases sector 3 first: a radio that stops
    halfway starts in its bootloader, and the bootloader route finishes the move from the same source. Everything is
    checked before the radio is handed to the stub: a move with no source, or with --codec keep, is refused there and
    nothing on the radio changes."""
    if not board.codec_former:
        return image, None
    probe = get_probe(args)
    codec = probe.get("codec") if probe else None
    former = codec in board.codec_former
    live = bool(probe) and "age_s" not in probe
    stray = []
    if live and not former and not board.codec_present(codec):
        wins = codecsave.descriptor_windows(args.port or probe.get("port"))
        if wins is None:
            say("codec    the codec descriptor could not be read; the stub checks it again before it erases anything")
        stray = _in_app(board, wins)
    if not (former or stray):
        return image, None
    where = ("is where earlier releases kept it (%s)" % codec if former else
             "has a window in flash this build uses (0x%08X, the descriptor in the radio's flash says so)" % stray[0][0])
    if args.codec == planmod.KEEP:
        raise UsageError("the radio's codec %s, so this install has to move it and can't keep it: nothing was written. "
                         "Run it again without --codec keep (rfoundry reads the codec back from the radio first)"
                         % where)
    saved = get_saved_codec(args, board, probe, move=True)
    stock = None if merged else load_stock(args)
    have_stock = stock is not None or bool(merged)
    if former:
        d = decide_codec(board, {}, args.codec, have_stock, probe, None, None, have_saved=saved is not None)
    elif saved is not None:
        d = Decision(planmod.MERGE, "the radio's codec %s: it moves, written from the codec copy" % where,
                     source="saved", moves=True)
    elif have_stock:
        d = Decision(planmod.MERGE, "the radio's codec %s: it moves, written from %s" % (
            where, "the codec merged into the image" if merged else "your stock file"), moves=True)
    else:
        raise UsageError("the radio's codec %s, and it could not be read back from the radio: nothing was written. "
                         "Start the radio with RadioFoundry and connect it (rfoundry reads the codec back and saves a "
                         "copy), or flash with --stock FILE (%s)" % (where, stock_hint(board)))
    say("codec    %s: %s" % (d.mode.upper(), d.why))
    if d.mode != planmod.MERGE:		# decide_codec merges or raises for a former layout unless asked to keep
        raise UsageError("the radio's codec %s, and this install can't keep it: nothing was written" % where)
    prof, segs, _ = codec_from_source(args, board, d, saved, stock, merged)
    try:
        image = stockfw.merge(image, prof, segs)
    except stockfw.StockError as e:
        raise UsageError(str(e))
    return image, (saved if d.source == "saved" else "image" if stock is None else "stock")


def stub_move_note(source):
    """What finishes a move the stub route started and didn't end, for each codec source"""
    if isinstance(source, Saved):
        return ("run the same install again (through the bootloader route, no --route, if the radio now starts in "
                "its bootloader): the codec copy saved in %s finishes the move" % source.path)
    if source == "stock":
        return ("run the same install again with the same --stock file (through the bootloader route, no --route, if "
                "the radio now starts in its bootloader): the codec is written from it")
    return ("run the same install again with the same image (through the bootloader route, no --route, if the radio now "
            "starts in its bootloader): the codec merged into it finishes the move")


def cmd_flash_stub(args, board, image, merged):
    """A radio with a flash stub route (stubroute.py): RadioFoundry must be running with stub entry."""
    if board.id not in stubroute.BOARDS:
        raise UsageError("the %s has no flash stub; use the bootloader route" % board.name)
    if args.simulate:
        raise UsageError("--simulate does not cover the stub route")
    image, source = stub_codec_move(args, board, image, merged)
    if board.stamp or args.model:
        # the model the radio reports now; with no answer here the image stays blank, and stubtool, which asks the radio
        # for its VERSION before the stub goes in, keeps the radio's model in it
        probe = get_probe(args, log=lambda *a: None)
        if args.model or (probe and "age_s" not in probe):
            image = stamp_image(args, board, None, image, running=(probe or {}).get("model"))
    if merged and source is None:
        warn("the codec in this image is ignored: the stub route keeps the radio's own codec")
    if source is None and (args.codec == "merge" or (args.stock and args.codec == "auto")):
        warn("the stub route never writes a codec; --stock is ignored (use the bootloader route to write one)")
    say("route    stub: the radio must be ON and run RadioFoundry built with CONFIG_STUB_ENTRY=y")
    if args.dry_run:
        say("dry run: %d bytes would be written (changed sectors only)" % len(image))
        return 0
    if not args.yes and not ask_yes("Write the changed sectors now?", default=True):
        return 1
    try:
        rc = stubroute.run(board, image, args.port, log=say)
    except stubroute.StubRouteError as e:
        raise UsageError(str(e))
    if rc and source is not None:
        say("note     the codec move may not have finished: " + stub_move_note(source))
    return rc


def _read_progress():
    """(progress, finish) for codecsave.read_codec: one dot for each window read (the read searches the layouts the board has
    and stops at the first that matches, so there is no total), the line ended by finish."""
    dots = []

    def progress():
        sys.stdout.write("." if dots else "reading  .")
        sys.stdout.flush()
        dots.append(1)

    def finish():
        if dots:
            sys.stdout.write("\n")
            sys.stdout.flush()
    return progress, finish


def cmd_flash_serial(args, board, man, app, slot):
    """The HR_C7000 radios over the programming cable (serialflash.py): the stub when the radio runs RadioFoundry with stub
    entry, else Baofeng's update mode."""
    sf = serialflash
    if args.simulate:
        raise UsageError("--simulate runs the DM-1701 bootloader model only")
    if args.key or args.stock_installed:
        raise UsageError("the %s needs no bootloader key and no --stock-installed" % board.name)
    stock = load_stock(args)
    try:
        dev = sf.find_cable(args.port)
    except sf.SerialError as e:
        if not args.dry_run:
            raise
        dev = None
        say("cable    none found (%s)" % e)
    probe = None
    offered = False
    if dev and not args.no_probe and args.route != sf.BOOTLOADER:
        probe = sf.probe(dev)
        if probe:
            pb = boards.from_debuglink_name(probe.get("board") or "")
            if pb is None or pb.id != board.id:
                raise UsageError("the radio on %s reported board %r, the image is for the %s: refusing"
                                 % (dev, probe.get("board"), board.name))
            offered = sf.stub_offered(dev)
            say("radio    RadioFoundry running on %s: board %s, git %s, codec %s, stub entry %s"
                % (dev, probe.get("board"), probe.get("git"), probe.get("codec"), "yes" if offered else "no"))
    left = (bool(dev) and not probe and not args.no_probe and args.route != sf.BOOTLOADER
            and sf.stub_left_running(dev, board.id))
    route, why = sf.choose_route(args.route, probe, offered, left)
    say("route    %s: %s" % (route.upper(), why))
    mode, cwhy, risk, expect_codec, source = sf.decide_codec(board, route, args.codec, slot is not None,
                                                             stock is not None, probe, left and route == sf.STUB)
    if mode == planmod.MERGE and source == "file":
        slot, name = sf.slot_from_file(board, app, stock)
        say("stock    %s verified (SHA-256), codec slot built" % name)
    say("codec    %s: %s" % (mode.upper(), cwhy))
    if risk:
        warn(risk)
    app = stamp_image(args, board, man, app, running=(probe or {}).get("model"))
    raw = sf.contiguous(board, app, slot if mode == planmod.MERGE else None)

    say("")
    say("plan:")
    for line in sf.describe(board, route, raw, mode):
        say("  " + line)
    say("")
    if args.dry_run:
        say("dry run: nothing was erased or written")
        return 0

    if route == sf.BOOTLOADER:
        for line in sf.update_mode_steps(board):
            say(line)
        if not args.yes:
            if not sys.stdin.isatty():
                raise UsageError("Baofeng's update mode needs you at the radio: run in a terminal, or pass --yes")
            try:
                input("Press Enter when the radio is in update mode (Ctrl-C stops; nothing is written yet) ")
            except EOFError:
                raise UsageError("stopped: nothing was written")
        say("waiting  for the update mode loader on %s (up to %d s)..." % (dev, args.wait))
    elif not args.yes and not ask_yes("Write the changed sectors now?", default=True):
        say("nothing done")
        return 1
    started, restarted = flash_started(args, board, man), True
    try:
        if route == sf.STUB:
            written, same, restarted = sf.flash_stub(dev, raw, log=lambda m: say("         " + m),
                                                     progress=_progress("bytes"), board_id=board.id,
                                                     left_running=left)
            say("done     %d sector(s) written, %d unchanged, every one checked by CRC; %s"
                % (written, same, "the radio restarts into RadioFoundry %s" % man.get("version") if restarted else
                   "turn the radio off and on to start RadioFoundry %s" % man.get("version")))
        else:
            sf.flash_bootloader(dev, raw, board, log=say, progress=_progress("blocks"), wait_s=args.wait,
                                name=os.path.basename(args.image or "rfoundry.bin"))
            say("done     the radio restarts into RadioFoundry %s" % man.get("version"))
    except BaseException as e:
        flash_finished(started, e)
        raise
    flash_finished(started)
    state.forget_probe()
    if args.no_verify or (route == sf.STUB and not restarted):
        return 0
    return verify_serial(dev, board, man, expect_codec)


# ---------------------------------------------------------------------------------------------------------------
# the vendor USB protocol (usbymodem.py): the read-only checks and the install through the bootloader

def ymodem_board(args, what):
    """The board for a usbymodem command: --board, else the only board with a [flash.ymodem] table."""
    board = pick_board(args.board, what, [b for b in boards.by() if getattr(b, "ymodem", None)])
    usbymodem.table(board)
    return board


def ymodem_connect(args, board, sim=None, wait_s=0):
    """The radio's link: a fake one for --simulate, else USB (usbymodem.connect)."""
    if sim is not None:
        return sim
    return usbymodem.connect(board, wait_s)


def ymodem_ready(args, board, mode):
    """The user confirms the radio's mode before rfoundry sends anything: both modes have the same USB ids, and what
    one does with the other's commands is not known (hardware page, USB identity)."""
    if mode == "normal":
        say("The radio must be switched on normally (not in its update mode), with the USB cable in.")
    else:
        say("The radio must be in its update mode: %s" % bootloader_steps(board))
    if args.yes:
        return
    if not sys.stdin.isatty():
        raise UsageError("rfoundry needs you to confirm the radio's mode: run in a terminal, or pass --yes")
    try:
        input("Press Enter when it is (Ctrl-C stops; nothing was sent yet) ")
    except EOFError:
        raise UsageError("stopped: nothing was sent")


def private_output(path):
    """Where a radio readout goes: a path the user gave, never an existing file, and never a file git would commit
    (AGENTS.md rule 2: flash dumps stay out of the repository). A path inside a git work tree must be ignored there."""
    if not path:
        raise UsageError("give -o FILE: where to keep the readout (outside the RadioFoundry checkout, or in its build/)")
    path = os.path.abspath(os.path.expanduser(path))
    if os.path.exists(path):
        raise UsageError("%s exists: rfoundry doesn't overwrite a readout; give another name" % path)
    d = os.path.dirname(path)
    while True:
        if os.path.exists(os.path.join(d, ".git")):
            import subprocess
            try:
                r = subprocess.run(["git", "-C", d, "check-ignore", "-q", "--no-index", "--", path],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                ignored = r.returncode == 0
            except OSError:
                ignored = False
            if not ignored:
                raise UsageError("%s is inside the git work tree %s and not ignored there: a readout of a radio must "
                                 "never be committed. Write it outside the checkout (or under its build/)" % (path, d))
            break
        up = os.path.dirname(d)
        if up == d:
            break
        d = up
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return path


def ymodem_session(args, board, sim=None):
    """An open stock firmware session (usbymodem.StockSession)."""
    if sim is None:
        ymodem_ready(args, board, "normal")
    sess = usbymodem.StockSession(ymodem_connect(args, board, sim, args.wait), board, log=say)
    try:
        sess.open()
    except BaseException:
        sess.close()
        raise
    return sess


def cmd_stock_info(args):
    """hardware page, section 13 step 3: the stock firmware's identity and memory map. Read only."""
    board = ymodem_board(args, "stock-info")
    sess = ymodem_session(args, board)
    try:
        say("model    %s (frame format: %d-byte length, %d bytes per read)"
            % (sess.model, sess.fmt["length_bytes"], sess.fmt["chunk"]))
        text = {item: sess.text(item) for item in sorted(usbymodem.TEXT_ITEMS)}
        for item, v in text.items():
            say("info     %-16s %s (item %d)" % (usbymodem.TEXT_ITEMS[item], v, item))
        for item, name in sorted(usbymodem.AREA_ITEMS.items()):
            if item in sess.fmt.get("skip_items", ()):	# the model's firmware doesn't know it (board.toml)
                say("area     %-14s item %2d: not on this firmware (%s), not asked" % (name, item, sess.model))
                continue
            try:
                lo, hi = sess.area(item)
            except usbymodem.ProtocolError as e:
                say("area     %-14s item %2d: %s" % (name, item, e))
                continue
            say("area     %-14s item %2d: 0x%06X - 0x%06X" % (name, item, lo, hi))
        for a, c in sorted(sess.custom.items()):
            say("item 13  0x%02X: %s" % (a, c.hex(" ")))
        try:
            usbymodem.check_firmware(board, sess.model, text[usbymodem.INFO_VERSION])
            say("verdict  rfoundry recognizes this firmware")
        except usbymodem.Refused as e:
            say("verdict  rfoundry would not write to this radio: %s" % e)
        say("(the device ID, item 2, isn't read: keep it out of anything you publish)")
    finally:
        sess.close()
    say("done     the radio leaves PC mode and restarts; nothing was written")
    return 0


def cmd_loader_info(args):
    """hardware page, section 13 step 4: the bootloader's name, from the handshake only (it erases nothing)."""
    board = ymodem_board(args, "loader-info")
    ymodem_ready(args, board, "loader")
    ld = usbymodem.Loader(ymodem_connect(args, board, None, args.wait), board, log=say)
    ident = ld.identify()
    say("loader   %s" % ident)
    try:
        usbymodem.check_loader(board, ident)
        say("verdict  accepted: rfoundry would install through it")
    except usbymodem.Refused as e:
        say("verdict  refused: %s" % e)
    say("done     nothing was erased or written. Switch the radio off (it stays in update mode until then)")
    return 0


def cmd_stock_read(args):
    """hardware page, section 13 step 5: program flash (the configuration block, the application) or SPI flash to a
    file the user names, never one git would commit. Read only."""
    board = ymodem_board(args, "stock-read")
    y = usbymodem.table(board)
    if args.config:
        mem, addr, n = "progmem", y["read_base"], board.app_base - y["read_base"]
    else:
        if args.mem is None or args.addr is None or args.length is None:
            raise UsageError("give --config, or --mem, --addr and --length")
        mem, addr, n = args.mem, args.addr, args.length
    out = private_output(args.output)
    sess = ymodem_session(args, board)
    try:
        progress = _progress_read()
        data = (sess.read_progmem(addr, n, progress) if mem == "progmem" else sess.read_spi(addr, n, progress))
    except ValueError as e:
        raise UsageError(str(e))
    finally:
        sess.close()
    with open(out, "xb") as f:
        f.write(data)
    say("wrote    %s: %s 0x%X..0x%X, %d bytes (keep it to yourself; never commit it)"
        % (out, "program flash" if mem == "progmem" else "SPI flash", addr, addr + n - 1, len(data)))
    return 0


def _progress_read():
    tty = sys.stdout.isatty()

    def progress(done, total):
        if tty:
            sys.stdout.write("\rreading  %d/%d bytes (%d%%)" % (done, total, done * 100 // total))
            if done == total:
                sys.stdout.write("\n")
            sys.stdout.flush()
    return progress


def ymodem_firmware(args, board, sim=None):
    """Who runs on the radio before its bootloader is asked to erase: RadioFoundry for this board (a live debug link
    answer), or a stock firmware check_firmware accepts. Anything else, and no answer, is refused."""
    if sim is None and not args.no_probe:
        p = debuglink.probe(args.port)
        if p:
            pb = boards.from_debuglink_name(p.get("board") or "")
            if pb is None or pb.id != board.id:
                raise usbymodem.Refused("the radio runs RadioFoundry for %r, the image is for the %s: refusing"
                                        % (p.get("board"), board.name))
            say("radio    RadioFoundry running on %s: board %s, git %s" % (p["port"], p["board"], p["git"]))
            return "RadioFoundry"
    sess = ymodem_session(args, board, sim)
    try:
        version = sess.version()
        usbymodem.check_firmware(board, sess.model, version)
    finally:
        sess.close()
    say("radio    stock firmware %s %s: recognized; it leaves PC mode and restarts" % (sess.model, version))
    return version


def ymodem_codec(args, board, raw, merged):
    """The image with the codec merged in, for a radio whose update mode takes one image and pads it over the codec's
    flash (registry ymodem "image"): the codec can't be kept, so every install writes it. From --stock (a plain
    readout of the radio's flash while it ran its stock firmware), else the codec merged into the image, else the copy
    read back from the radio now or saved from it earlier (codecsave.py). Everything is checked before the radio is
    asked to erase. With no source the image goes on as it is (FM works, DMR has no voice), unless --codec merge asked
    for the codec"""
    if args.codec == planmod.KEEP:
        raise UsageError("the %s's update mode erases the codec's flash with every install, so the codec can't be kept: "
                         "every install writes it (run without --codec keep)" % board.name)
    stock = load_stock(args)
    saved = None
    if stock is not None:
        d = Decision(planmod.MERGE, "written from your stock file")
    elif merged:
        d = Decision(planmod.MERGE, "written from the codec merged into the image")
    else:
        saved = get_saved_codec(args, board, None if args.simulate else get_probe(args))
        if saved is None:
            how = ("flash with --stock FILE (%s), or start the radio with RadioFoundry and its codec and connect it "
                   "(rfoundry reads the codec back and saves a copy)" % stock_hint(board))
            if args.codec == planmod.MERGE:
                raise UsageError("--codec merge: there is no copy of the %s's codec; %s. Nothing was sent"
                                 % (board.name, how))
            warn("no codec: the update mode erases the codec's flash and there is no copy of it, so the image goes on "
                 "without it (FM works; DMR has no voice and can't transmit). For the codec, %s" % how)
            return raw
        d = Decision(planmod.MERGE, "written from the codec copy (%s)" % (
            "read back from the radio" if saved.origin == "radio" else saved.path), source="saved")
    say("codec    MERGE: every install writes it (the update mode erases its flash); %s" % d.why)
    prof, segs, _ = codec_from_source(args, board, d, saved, stock, merged)
    try:
        return stockfw.merge(raw, prof, segs)
    except stockfw.StockError as e:
        raise UsageError(str(e))


def cmd_flash_ymodem(args, board, man, image, merged):
    """The bootloader's update mode over USB (usbymodem.py), behind every gate: the image, the protected regions, the
    firmware on the radio, the bootloader's name. A board with a codec route gets the codec merged in (ymodem_codec)."""
    if args.key or args.stock_installed:
        raise UsageError("the %s's route needs no --key or --stock-installed" % board.name)
    if not board.codec.windows and (merged or args.stock or args.codec == planmod.MERGE):
        raise UsageError("the %s has no codec route yet: its route writes the image as it is (no codec merge or "
                         "--stock)" % board.name)
    if args.route != serialflash.AUTO:
        raise UsageError("--route is not for the %s%s" % (board.name, " (--route stub updates it while it runs RadioFoundry)"
                                                           if board.id in stubroute.BOARDS else ""))
    if args.simulate not in (None, "stock"):
        raise UsageError("--simulate stock is the only simulation of the %s's route" % board.name)
    segs = mf.segments(man, image)
    if len(segs) != 1 or segs[0][0] != board.app_base:
        raise UsageError("the image must be one range from 0x%08X" % board.app_base)
    raw = segs[0][1]
    if board.codec.windows:
        raw = ymodem_codec(args, board, raw, merged)
    name = os.path.basename(args.image or "rfoundry.bin")
    return ymodem_install(args, board, raw, name, "it starts RadioFoundry %s" % man.get("version"),
                          lambda: flash_started(args, board, man))


def ymodem_install(args, board, raw, name, after, report=None):
    """The checks and the install through the bootloader (flash, stock-restore): the image (prepare_image), the plan,
    the firmware on the radio (unless --skip-firmware-check), the bootloader's name, then erase and write."""
    try:
        img = usbymodem.prepare_image(board, raw)
    except usbymodem.Refused as e:
        raise UsageError("refusing the image: %s. Nothing was sent" % e)
    length = usbymodem.file_length(board, raw)
    say("")
    say("plan:")
    for line in usbymodem.plan_lines(board, img, name, length):
        say("  " + line)
    say("")
    if args.dry_run:
        say("dry run: nothing was sent to the radio (the firmware and bootloader checks run only on a real install)")
        return 0
    normal = loader = None
    if args.simulate:
        from . import fakeymodem
        say("SIMULATION: a fake radio, nothing is sent to any device")
        normal = fakeymodem.FakeRadio(board, "normal", version=usbymodem.table(board)["firmware"][0] + ".sim")
        loader = fakeymodem.FakeRadio(board, "loader", flash=normal.flash)
    if args.skip_firmware_check:
        # the radio's application doesn't come up on USB (an image whose USB doesn't start): only the bootloader's
        # name stands between this and the erase, as it does for the vendor tool
        warn("--skip-firmware-check: the firmware on the radio is not checked; the bootloader's name still is")
    else:
        ymodem_firmware(args, board, normal)
    if loader is None:
        ymodem_ready(args, board, "loader")
    ld = usbymodem.Loader(ymodem_connect(args, board, loader, args.wait), board, log=say)
    ident = ld.handshake()
    say("loader   %s: accepted" % ident)
    if not (args.yes or loader is not None) and not ask_yes("Erase and write the application now?", default=True):
        say("nothing done (switch the radio off)")
        return 1
    started = None if loader is not None or report is None else report()
    try:
        ld.install(img, name, _progress("blocks"), length)
    except BaseException as e:
        flash_finished(started, e)
        if isinstance(e, usbymodem.ProtocolError):
            raise UsageError("%s. The bootloader is never written: enter the update mode again (%s) and run the same "
                             "command" % (e, bootloader_steps(board)))
        raise
    flash_finished(started)
    say("done     switch the radio off and on: %s" % after)
    if args.simulate:
        ok = loader.done and not loader.violations and \
            bytes(loader.flash[board.app_base - board.rom_base:][:len(img)]) == img
        say("sim      %d blocks, erase %s, header length %d, %s" % (len(loader.blocks), "yes" if loader.erased else "no",
                                                                    loader.length_in_header()[1],
                                                                    "PASS" if ok else "FAIL"))
        return 0 if ok else 1
    return 0


def cmd_stock_restore(args):
    """The way back to stock: a readout of the application area (rfoundry stock-read, before RadioFoundry went on)
    written back through the bootloader, with the trailing 0xFF trimmed to a size it takes. Every gate of flash."""
    board = ymodem_board(args, "stock-restore")
    if args.simulate not in (None, "stock"):
        raise UsageError("--simulate stock is the only simulation of the %s's route" % board.name)
    with open(os.path.expanduser(args.readout), "rb") as f:
        data = f.read()
    try:
        raw = usbymodem.trim_readout(board, data)
    except usbymodem.Refused as e:
        raise UsageError("refusing the readout: %s. Nothing was sent" % e)
    say("readout  %s: %d bytes, %d after the trailing 0xFF (erased flash) is cut" % (
        os.path.basename(args.readout), len(data), len(raw)))
    return ymodem_install(args, board, raw, os.path.basename(args.readout), "it starts the stock firmware again")


def _anytone_connect(args, board):
    """The radio in update mode: (Radio, model, variant code). Nothing is written."""
    for line in bootloader_steps_lines(board):
        say(line)
    radio = atmod.Radio(atmod.open_port(args.port), log=say, hello=atmod.hello_of(board))
    radio.hello()
    model, hw, ver = radio.identify()
    got = atmod.variant_of(board, model)
    say("radio    update mode, model %s (hardware %d, protocol %s): %s"
        % (model, hw, ver, "%s, %s" % (got, board.variant_name(got)) if got else "not a %s" % board.name))
    return radio, model


def bootloader_steps_lines(board):
    return ["update mode: " + s for s in board.bootloader_steps]


def _anytone_write(args, board, man, radio, addr, data, what):
    if not args.yes and not ask_yes("Write %s (%d bytes) now?" % (what, len(data)), default=True):
        say("nothing done")
        return 1
    started = flash_started(args, board, man) if man else None
    try:
        n = radio.write(addr, data, progress=_progress("frames"))
    except BaseException as e:
        flash_finished(started, e)
        raise
    flash_finished(started)
    say("done     %d frames written and acknowledged; the radio installs %s and restarts" % (n, what))
    return 0


def cmd_flash_anytone(args, board, man, data):
    """The AnyTone update mode (anytone.py): the radio is identified by its model answer, and an image for
    another MCU is refused. The image goes in as it is: it needs nothing from the stock file."""
    if args.simulate or args.key or args.stock_installed or args.route != serialflash.AUTO:
        raise UsageError("the %s takes none of --simulate, --key, --stock-installed, --route" % board.name)
    if args.stock or args.codec != "auto":
        warn("the %s image needs nothing from the stock file: --stock and --codec are ignored" % board.name)
    atmod.check_fits(board, board.app_base, data)
    say("")
    say("plan:")
    say("  write %d bytes at 0x%08X through the update mode (%d frames)"
        % (len(data), board.app_base, atmod.frames_needed(len(data))))
    if board.stamp or args.model:
        say("  the model goes in the image stamp once the update mode answers (docs/spec/image-stamp.md)")
    say("")
    if args.dry_run:
        say("dry run: nothing was written")
        return 0
    # a radio that runs RadioFoundry now keeps its model: asked before it goes into update mode
    running = None
    if (board.stamp or args.model) and not args.no_probe:
        p = debuglink.probe() or state.recent_probe()
        pb = boards.from_debuglink_name((p or {}).get("board") or "")
        running = p.get("model") if pb is not None and pb.id == board.id else None
    radio, model = _anytone_connect(args, board)
    got = atmod.check_install(board, model, args.variant)
    # the application starts the data, so the manifest's stamp offset holds there too
    data = stamp_image(args, board, man, data, running=running, identity=model)
    note = board.variant_notice(got)
    if note:
        say("note: %s" % note)
    if not accept_variant(args, board, got):
        say("nothing done")
        return 1
    rc = _anytone_write(args, board, man, radio, board.app_base, data, "RadioFoundry %s" % man.get("version"))
    if rc == 0:
        state.forget_probe()
    return rc


def cmd_restore_stock(args):
    """A vendor firmware set back through the update mode, for the radio whose model its .spi names"""
    board = pick_board(args.board, "restore-stock", boards.by(family="anytone-update"))
    if board.family != "anytone-update":
        raise UsageError("restore-stock is for the radios with a vendor update mode (%s); the others go back to "
                         "stock with the manufacturer's tool or a backup" % ", ".join(
                             b.name for b in boards.by(family="anytone-update")))
    addr, data, models = atmod.read_stock(os.path.expanduser(args.cdd))
    atmod.check_fits(board, addr, data, board.restore_end)
    say("stock    %s: %d bytes at 0x%08X, for model %s" % (os.path.basename(args.cdd), len(data), addr,
                                                         " or ".join(sorted(models))))
    if args.dry_run:
        say("dry run: nothing was written")
        return 0
    radio, model = _anytone_connect(args, board)
    atmod.check_restore(board, model, models, args.variant)
    return _anytone_write(args, board, None, radio, addr, data, "the stock firmware")


def verify_serial(dev, board, man, expect_codec, wait_s=25, probe_fn=None, sleep=time.sleep):
    """After the restart: RadioFoundry's VERSION over the cable, compared with what was flashed."""
    say("checking the radio after the restart (up to %d s; --no-verify skips this)..." % wait_s)
    p = serialflash.wait_for_rfoundry(dev, wait_s, probe_fn, sleep)
    if p is None:
        say("the radio did not answer on its debug link. If its screen shows RadioFoundry, all is well. If it stays dark, "
            "flash again through update mode (--route bootloader).")
        return 0
    want_git = man.get("git")
    if want_git and want_git != "unknown" and not (p.get("git") or "").startswith(want_git):
        warn("the radio reports git %s, the image is %s" % (p.get("git"), want_git))
        return 1
    say("radio    running RadioFoundry git %s, codec %s" % (p.get("git"), p.get("codec")))
    if board.codec_present(p.get("codec")):
        say("ok       DMR voice is ready")
        return 0
    say("note     the radio has no usable codec (codec=%s): FM works, DMR voice is off. Flash again with --stock FILE "
        "(a program flash read of this radio: stubtool.py PORT --progmem FILE)" % p.get("codec"))
    return 0 if not expect_codec else 1


def report_simulation(board, p, dev, before, d):
    ok = True
    erased = [hex(a) for a in dev.erased]
    say("sim      erased %s; %d blocks written; vendor commands %s; exit %s"
        % (", ".join(erased), dev.blocks, dev.vendor, "yes" if dev.exited else "NO"))
    for s in board.codec_sectors():
        same = dev.read(s.addr, s.size) == before[s.addr - 0x08000000:s.end - 0x08000000]
        if d.mode == planmod.KEEP:
            say("sim      codec sector %d %s" % (s.index, "unchanged" if same else "CHANGED"))
            ok = ok and same
    for st in p.writes:
        want = b"".join(b for _, b in st.blocks)
        got = dev.read(st.sector.addr, len(want))
        if got != want:
            say("sim      sector %d content MISMATCH" % st.sector.index)
            ok = False
    if dev.violations:
        say("sim      %d bytes programmed over non-erased flash" % len(dev.violations))
        ok = False
    say("sim      %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def verify_after(args, board, man, d, wait_s=25, learned=None):
    """After the reset: wait for RadioFoundry's debug link and compare its git and codec with what was flashed; store
    what the original firmware's version settled (learned, store_learned)."""
    hint = learned_hint(board, learned) if learned and learned["choice"] else None
    if debuglink.find_ports() is None:
        say("(install pyserial to have rfoundry check the radio after flashing)")
        if hint:
            say("note     " + hint)
        return 0
    say("checking the radio after the restart (up to %d s; --no-verify skips this)..." % wait_s)
    end = time.monotonic() + wait_s
    p = None
    while time.monotonic() < end and p is None:
        time.sleep(1.0)
        p = debuglink.probe(args.port)
    if p is None:
        say("the radio did not answer on its debug link. If its screen shows RadioFoundry, all is well (an FM-only build "
            "without USB has no debug link). If the screen stays dark, flash again from the bootloader.")
        if hint:
            say("note     " + hint)
        return 0
    pb = boards.from_debuglink_name(p.get("board") or "")
    if pb is None or pb.id != board.id:
        # another radio running RadioFoundry answered first (no --port): nothing of it is remembered or changed
        say("the %s answered on %s, not the %s: not checked. Run 'rfoundry probe --port PORT' with the %s's port to "
            "check it" % (p.get("board"), p["port"], board.name, board.name))
        if hint:
            say("note     " + hint)
        return 0
    state.remember_probe(p)
    store_learned(p["port"], board, learned)
    hwopt_prompt(p["port"], board)
    want_git = man.get("git")
    if want_git and want_git != "unknown" and not (p.get("git") or "").startswith(want_git):
        warn("the radio reports git %s, the image is %s" % (p.get("git"), want_git))
        return 1
    say("radio    running RadioFoundry git %s, codec %s" % (p.get("git"), p.get("codec")))
    if board.codec_present(p.get("codec")):
        say("ok       DMR voice is ready")
        return 0
    say("note     the radio has no usable codec (codec=%s): FM works, DMR voice is off. Flash again with --stock "
        "FILE (%s)" % (p.get("codec"), stock_hint(board)))
    return 0 if not d.expect_codec else 1


def cmd_probe(args):
    p = debuglink.probe(args.port, log=say)
    if p is None:
        if debuglink.find_ports() is None:
            raise UsageError("pyserial is not installed (pip install pyserial, or use the rfoundry executable)")
        raise UsageError("no radio running RadioFoundry found on USB (1FC9:0094). Start it normally (not in the bootloader) "
                         "and connect the cable; stock firmware has no debug link")
    state.remember_probe(p)
    b = boards.from_debuglink_name(p.get("board") or "")
    say("radio    %s on %s, RadioFoundry git %s, chip %s" % (p.get("board"), p["port"], p.get("git"), p.get("uid") or "?"))
    say("codec    %s" % p.get("codec"))
    if b and b.codec_present(p.get("codec")):
        say("ok       the codec can be kept: 'rfoundry flash' will leave the codec sectors alone (remembered for "
            "%d min)" % (state.PROBE_MAX_AGE_S // 60))
    elif p.get("codec") is None:
        say("note     this RadioFoundry build doesn't report its codec; flash with --stock once to be sure")
    elif b and p.get("codec") in b.codec_former:
        say("ok       the codec is where earlier releases kept it: 'rfoundry flash' reads it back from the radio and "
            "moves it")
    else:
        say("note     no codec to keep; flash with --stock FILE (%s)" % stock_hint(b))
    return 0


def cmd_detect(args):
    if args.board and boards.get(args.board).family == "anytone-update":
        board = boards.get(args.board)
        radio, model = _anytone_connect(args, board)
        got = atmod.variant_of(board, model)
        if got is None:
            return 1
        runs = board.variant_boards.get(got)
        why = board.variant_blocked(got)
        say("         %s" % ("RadioFoundry can't be installed on it yet: %s" % why if why else
                            "RadioFoundry installs on it" if runs == board.id else
                            "RadioFoundry installs on it with the %s image (board %s)" % (runs, runs) if runs else
                            "no RadioFoundry image for this variant: only its stock firmware can be written"))
        note = board.variant_notice(got) if not why and runs else None
        if note:
            say("         %s" % note)
        return 0
    p = debuglink.probe(args.port, log=say) if not args.no_probe else None
    if p:
        say("RadioFoundry      %s on %s: git %s, codec %s" % (p.get("board"), p["port"], p.get("git"), p.get("codec")))
    elif debuglink.find_ports() is None:
        say("RadioFoundry      (pyserial not installed: not checked)")
    else:
        say("RadioFoundry      no radio running RadioFoundry on USB")
    ym = [b for b in ([boards.get(args.board)] if args.board else boards.by()) if getattr(b, "ymodem", None)]
    if ym:
        found = detect_ymodem(ym)
        if args.board:
            return 0 if found else 1
    usb = dfumod.import_usb()
    # every USB DFU bootloader the registry knows, each USB id once (radios of one vendor share theirs)
    cands = [boards.get(args.board)] if args.board else boards.by(family="usb-dfu")
    devs, ids = [], []
    for b in cands:
        if b.dfu_ids not in ids:
            ids.append(b.dfu_ids)
            devs += [(b, d) for d in dfumod.find(usb, b)]
    if not devs:
        say("DFU      no bootloader (%s) found" % ", ".join("%04X:%04X" % i for i in ids))
        return 0 if p else 1
    for board, dev in devs:
        fp = dfumod.fingerprint(usb, dev)
        say("DFU      %04X:%04X string 1 %r, manufacturer %r, product %r, serial %r"
            % (board.dfu_ids + (fp["string1"], fp["manufacturer"], fp["product"], fp["serial"])))
        for i in fp["interfaces"]:
            say("         layout %r" % i)
        if dfumod.normal_mode(fp["interfaces"], None if args.board is None else board):
            say("         the radio switched on normally, not its bootloader: rfoundry won't flash it")
        elif "AnyRoad" in (fp["string1"] or ""):
            say("         a TYT/Baofeng AnyRoad bootloader (DM-1701, MD-UV380, MD-9600 and others share it; the model "
                "isn't reported, rfoundry goes by the image, the debug link probe or --board)")
        else:
            say("         not the radio's own bootloader (ST's ROM loader?): rfoundry won't flash it")
    return 0


def detect_ymodem(cands, usb=None, sysfs="/sys"):
    """The radios on the vendor USB protocol: their descriptors (hardware page, section 13 step 2; nothing is sent to
    the firmware) and, on Linux, whether usblp holds them. True when one was found."""
    usb = usb or usbymodem.import_usb()
    found, seen = False, []
    for b in cands:
        y = b.ymodem
        if (y["vid"], y["pid"]) in seen:
            continue
        seen.append((y["vid"], y["pid"]))
        held = usbymodem.usblp_bound(y["vid"], y["pid"], sysfs)
        if held:
            say(usbymodem.unbind_help(y["vid"], y["pid"], held))
        devs = usbymodem.find(usb, b)
        if not devs:
            say("USB      no %04X:%04X (%s) found" % (y["vid"], y["pid"], b.name))
        for dev in devs:
            found = True
            d = usbymodem.describe(usb, dev)
            say("USB      %04X:%04X bcdDevice %s, manufacturer %r, product %r, serial %r"
                % (y["vid"], y["pid"], d["bcdDevice"], d["manufacturer"], d["product"], d["serial"]))
            for i in d["interfaces"]:
                say("         config %d interface %d alt %d class %s, endpoints %s"
                    % (i["config"], i["number"], i["alt"], i["class"],
                       ", ".join("%s %s %d" % e for e in i["endpoints"]) or "none"))
            say("         (the same ids in normal mode and in the update mode: rfoundry can't tell them apart here)")
    return found


def cmd_key(args):
    if not args.stock:
        p = None if args.board else debuglink.probe(args.port, log=say)
        board = (p and boards.from_debuglink_name(p.get("board") or "")) or pick_board(args.board, "key")
        key = bootkey.from_radio(board, args.port, log=say)
        if not key:
            raise UsageError("no radio running RadioFoundry gave the %s bootloader key: connect it, or use --stock FILE"
                             % board.name)
        key = dfumod.check_key(key, board)
        say("key      read from the radio's bootloader and verified (SHA-256 %s...)" % board.key_sha256[:16])
    else:
        with open(os.path.expanduser(args.stock), "rb") as f:
            stock = f.read()
        if not stockfw.is_container(stock):
            raise UsageError("%s is not a stock firmware file: the key comes from the stock file or the radio, never "
                             "from a flash readout" % args.stock)
        what = stockfw.identify(stock)
        say("stock    %s" % (what or "unknown file (trying anyway)"))
        board = stock_board(stock, args.board)
        prof = stockfw.PROFILES.get(stockfw.sha256(stock))
        if prof is not None and stockfw.codec_only(prof):
            raise UsageError(stockfw.codec_only(prof))
        try:
            key = dfumod.check_key(stockfw.derive_key(stock, board.key_sha256), board)
        except stockfw.StockError as e:
            raise UsageError(str(e))
        say("key      derived and verified (SHA-256 %s...)" % board.key_sha256[:16])
    out = state.key_path(board.id) if args.save else args.output
    if not out:
        say("(use -o FILE or --save to keep it; flash commands also get it from --stock or from the radio each time)")
        return 0
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as f:
        f.write(key)
    say("wrote    %s (keep it to yourself; never commit it)" % out)
    return 0


def cmd_merge(args):
    with open(os.path.expanduser(args.image), "rb") as f:
        image = f.read()
    with open(os.path.expanduser(args.stock), "rb") as f:
        stock = f.read()
    board = stock_board(stock, args.board)
    key = None
    prof = stockfw.PROFILES.get(stockfw.sha256(stock))
    if stockfw.is_container(stock) and not (prof and stockfw.codec_only(prof)):	# a codec-only file: its own key
        key = (dfumod.load_key(args.key, board) if args.key
               else dfumod.check_key(stockfw.derive_key(stock, board.key_sha256), board))
    # a release image comes with its manifest: check the two belong together
    man_path = os.path.splitext(os.path.expanduser(args.image))[0] + ".json"
    if os.path.exists(man_path):
        mf.verify(mf.load(man_path), image, board.id)
    mf.check_names(board, image)
    prof, segs = stock_codec(stock, key, board.id)
    try:
        merged = stockfw.merge(image, prof, segs)
    except stockfw.StockError as e:
        raise UsageError(str(e))
    with open(args.output, "wb") as f:
        f.write(merged)
    say("wrote    %s (%d bytes, contains the proprietary codec: keep it to yourself)" % (args.output, len(merged)))
    return 0


def cmd_download(args):
    board = pick_board(args.board, "download")
    opts = resolve_options(args, board, None, need_all=True)
    img, man = relmod.fetch(board.image_id(opts), args.release, args.repo, dest=args.output, log=say)
    with open(img, "rb") as f:
        mf.verify(mf.load(man), f.read(), board.id)
    say("ok       %s\n         %s" % (img, man))
    return 0


def build_parser():
    ap = argparse.ArgumentParser(prog="rfoundry", description="Flash RadioFoundry onto a radio, keeping or "
                                 "writing the radio's own AMBE codec.", epilog=EPILOG,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version="rfoundry " + __version__)
    sub = ap.add_subparsers(dest="cmd")

    def common(p):
        p.add_argument("--board", help="radio model (%s); normally taken from the manifest and the radio" % ", ".join(sorted(boards.BOARDS)))
        p.add_argument("--port", help="the radio's serial port when it runs RadioFoundry (found by USB ID otherwise); DM-1801 "
                       "Pro, DM-32UV: the programming cable's port (found when it is the only USB-serial cable)")
        p.add_argument("--no-probe", action="store_true", help="don't ask a running RadioFoundry radio over its debug link")
        p.add_argument("--option", action="append", metavar="NAME=VALUE", help="a hardware build option, such as "
                       "BAND=vhf on the MD-380 (normally taken from the board name the radio reports)")

    def skip_check(p):
        p.add_argument("--skip-firmware-check", action="store_true",
                       help="radios installed through the vendor USB update mode: the radio's application doesn't "
                            "come up on USB (an image whose USB doesn't start), so its firmware can't be checked. The "
                            "bootloader's name is still checked before anything is erased")

    f = sub.add_parser("flash", help="flash a release image", formatter_class=argparse.RawDescriptionHelpFormatter)
    f.add_argument("image", nargs="?", help="image file (.bin, with its .json manifest next to it, or with the codec merged in)")
    f.add_argument("--release", metavar="VERSION", help="download this release (v26.11, or latest) from GitHub")
    f.add_argument("--manifest", help="the manifest, when it isn't next to the image")
    f.add_argument("--repo", default=relmod.DEFAULT_REPO, help="GitHub repository (default %(default)s)")
    f.add_argument("--codec", choices=("auto", "keep", "merge"), default="auto",
                   help="auto (default): keep the radio's codec when that is known to be safe, else write it from "
                        "--stock; keep: never touch the codec sectors; merge: write the codec from --stock")
    f.add_argument("--stock", metavar="FILE", help="the radio's stock firmware file (codec source; also gives the key), "
                   "or a read of the radio's program flash while it ran its stock firmware (stub/stubtool.py PORT "
                   "--progmem FILE; the codec only)")
    f.add_argument("--stock-installed", metavar="VERSION",
                   help="the stock firmware the radio runs now, e.g. \"V02.06 CSV\" (instead of the question)")
    f.add_argument("--key", metavar="FILE", help="the 1024-byte bootloader key (else derived from --stock)")
    f.add_argument("--dry-run", action="store_true", help="print the sectors that would be erased and written; "
                   "touch nothing")
    f.add_argument("--yes", "-y", action="store_true", help="don't ask")
    f.add_argument("--wait", type=int, default=120, help="seconds to wait for the bootloader (default 120)")
    f.add_argument("--route", choices=serialflash.ROUTES, default=serialflash.AUTO,
                   help="DM-1801 Pro, DM-32UV: auto (default): the stub when the radio runs RadioFoundry with stub entry, else "
                        "Baofeng's update mode; stub; bootloader (update mode, PTT and SK1 at power-on)")
    f.add_argument("--variant", metavar="CODE", help="radios with a vendor update mode: the hardware variant you know "
                   "the radio is (board.toml [hardware] variants); refused if the radio says otherwise")
    f.add_argument("--no-verify", action="store_true", help="don't check the radio after it restarts")
    f.add_argument("--model", metavar="MODEL", help="radios sold under several names: the model the radio shows (a "
                   "look id or model from the board's registry entry). Default: the model the radio reports, else what "
                   "its update mode's identity settles, else the board's own")
    f.add_argument("--no-version-read", action="store_true",
                   help="a radio whose hardware revision follows its original firmware (board.toml "
                        "[flash.original_version]): don't read that firmware's version before the bootloader")
    f.add_argument("--no-reporting", action="store_true",
                   help="don't send the RadioFoundry project the radio model, build and result of this flash")
    f.add_argument("--simulate", choices=("stock", "rfoundry-codec", "rfoundry-nocodec", "blank"),
                   help="run against a fake radio (testing: no USB); --stock synthetic gives a synthetic stock file")
    skip_check(f)
    common(f)
    f.set_defaults(fn=cmd_flash)

    p = sub.add_parser("probe", help="ask a radio running RadioFoundry whether its codec can be kept")
    p.add_argument("--port")
    p.set_defaults(fn=cmd_probe)

    d = sub.add_parser("detect", help="look for the radio: running RadioFoundry and/or in its bootloader")
    common(d)
    d.set_defaults(fn=cmd_detect)

    k = sub.add_parser("key", help="get the bootloader key from a radio running RadioFoundry, or from a stock firmware file")
    k.add_argument("--stock", help="derive it from this stock file instead of reading it from the radio")
    k.add_argument("--port")
    k.add_argument("-o", "--output")
    k.add_argument("--save", action="store_true", help="keep it in rfoundry's settings directory")
    k.add_argument("--board")
    k.set_defaults(fn=cmd_key)

    m = sub.add_parser("merge", help="write an image with the codec merged in, to a file (for other tools)")
    m.add_argument("image")
    m.add_argument("--stock", required=True, help="stock firmware file, or a program flash read of a radio on its "
                   "stock firmware")
    m.add_argument("--key")
    m.add_argument("-o", "--output", required=True)
    m.add_argument("--board")
    m.set_defaults(fn=cmd_merge)

    def ymodem(p, what):
        p.add_argument("--board", help="radio model (a board with a [flash.ymodem] table)")
        p.add_argument("--wait", type=int, default=10, help="seconds to wait for the radio on USB (default 10)")
        p.add_argument("--yes", "-y", action="store_true", help="don't ask whether the radio is in %s" % what)

    si = sub.add_parser("stock-info", help="read only: the stock firmware's model, version and memory map over USB")
    ymodem(si, "normal mode")
    si.set_defaults(fn=cmd_stock_info)

    li = sub.add_parser("loader-info", help="read only: the bootloader's name, from its handshake (erases nothing)")
    ymodem(li, "its update mode")
    li.set_defaults(fn=cmd_loader_info)

    sr = sub.add_parser("stock-read", help="read only: program flash or SPI flash through the stock firmware, to a file")
    ymodem(sr, "normal mode")
    sr.add_argument("--config", action="store_true", help="the configuration block: program flash from the read "
                    "window's start to the application")
    sr.add_argument("--mem", choices=("progmem", "spi"))
    sr.add_argument("--addr", type=lambda v: int(v, 0), help="start: an absolute program flash address, or an SPI "
                    "flash offset")
    sr.add_argument("--length", type=lambda v: int(v, 0))
    sr.add_argument("-o", "--output", required=True, help="the file (new; outside the checkout or ignored by git: "
                    "keep it to yourself)")
    sr.set_defaults(fn=cmd_stock_read)

    rs = sub.add_parser("stock-restore", help="write a stock application readout (stock-read) back through the "
                        "bootloader: the way back to the stock firmware")
    ymodem(rs, "the mode each step asks for")
    rs.add_argument("readout", help="the application area as stock-read wrote it (from the image's start to the end "
                    "of flash); trailing 0xFF is trimmed")
    rs.add_argument("--port", help="the radio's serial port when it runs RadioFoundry (found by USB ID otherwise)")
    rs.add_argument("--no-probe", action="store_true", help="don't ask a running RadioFoundry radio over its debug link")
    rs.add_argument("--dry-run", action="store_true", help="check the readout and print the plan; send nothing")
    rs.add_argument("--simulate", choices=("stock",), help="run against a fake radio (testing: no USB)")
    skip_check(rs)
    rs.set_defaults(fn=cmd_stock_restore)

    r = sub.add_parser("restore-stock", help="write a vendor firmware set back through the radio's update mode "
                       "(radios with a vendor update mode)")
    r.add_argument("cdd", help="the vendor firmware .CDD, with its .CDI and .spi beside it")
    r.add_argument("--board")
    r.add_argument("--port", help="the radio's USB serial port (found when it is the only one)")
    r.add_argument("--variant", metavar="CODE", help="the hardware variant you know the radio is")
    r.add_argument("--dry-run", action="store_true", help="check the files, touch nothing")
    r.add_argument("--yes", "-y", action="store_true", help="don't ask")
    r.add_argument("--no-reporting", action="store_true", help="don't send the RadioFoundry project the result")
    r.set_defaults(fn=cmd_restore_stock)

    g = sub.add_parser("download", help="download a release image and manifest, verified")
    g.add_argument("--release", default="latest")
    g.add_argument("--repo", default=relmod.DEFAULT_REPO)
    g.add_argument("-o", "--output", help="directory (default: rfoundry's cache)")
    g.add_argument("--board")
    g.add_argument("--option", action="append", metavar="NAME=VALUE", help="a hardware build option (BAND=vhf)")
    g.set_defaults(fn=cmd_download)
    return ap


def main(argv=None):
    ap = build_parser()
    args = ap.parse_args(argv)
    if not getattr(args, "fn", None):
        ap.print_help()
        return 2
    try:
        return args.fn(args)
    except (UsageError, mf.ManifestError, planmod.PlanError, dfumod.DfuError, relmod.ReleaseError,
            stockfw.StockError, serialflash.SerialError, usbymodem.ProtocolError, usbymodem.Refused, atmod.UpdateError,
            KeyError) as e:
        print("error: %s" % (e.args[0] if isinstance(e, KeyError) and e.args else e), file=sys.stderr)
        return 2
    except OSError as e:
        print("error: %s" % e, file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("\ninterrupted", file=sys.stderr)
        return 130
