#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Fixtures for the web flasher's tests, made with rfoundry itself, so the JavaScript port is checked against the
Python it was ported from (site/tests/flasher.test.mjs):

  - a synthetic DM-1701 stock file and its key (rfoundry's stockfw.build_synthetic_stock), with its profile
  - one synthetic stock file per codec layout of every placed profile, with what stockfw.extract and plan.py make of
    it (site/tests/stocklayouts.test.mjs), and every profile's readout name (stockfw.layout_name)
  - a plain image standing in for a file known to hold no codec, and rfoundry's message for it
  - a synthetic MD-UV380 stock file and a read of the internal flash of a radio running it, with the codec rfoundry's
    stockfw.from_flash finds in the read
  - plans for a synthetic image in keep and merge mode, as plan.describe() prints them
  - a release manifest for that image (manifest.generate)
  - the site's data files (radios, features, variants, flash boards, the C7000 stub), as site/build.py writes them
  - for the HR_C7000 radios: an LZ4 block from stubtool's encoder, and a synthetic program flash with a codec at
    made-up addresses, its profile, what hrc7000_codec.locate() finds and the slot hrc7000_codec.merge() builds from it
  - for the Baofeng updater: the bytes tools/serial_loader.py's Flasher sends to its FakeBootloader for a small image
    (block numbers wrapping, three blocks damaged on the line), so bfloader.js is checked byte for byte against it
  - for the AnyTone update mode: frames and the bytes rfoundry's anytone.Radio sends its FakeRadio for a small write
  - for the STM32F4 loader: each radio's board record from stub/f4stub.py config_record(), and the HELLO replies its
    simulated stub (FakeF4) gives before and after CONFIG, so f4stub.js sends and parses the Python tool's bytes; and
    f4stub's test profile, a board with other SPI wiring
  - for the USB HID update route: a synthetic stock update file with a made-up codec (the rfoundry tests' builders), what
    updatefile.py and k22fcodec.py make of it with an application image, and every frame hidboot's updater sends to
    its model loader, so site/tests/hidboot.test.mjs checks hidboot.js and k22fcodec.js byte for byte
  - for the K22F stub: a board's record from stub/f4stub.py config_record(), the HELLO replies its simulated stub
    (FakeF4) gives before and after CONFIG, and two installs on a simulated flash (the application alone, then an
    image merged with the codec) with the sectors f4stub.py erases and the flash it leaves, so
    site/tests/k22stub.test.mjs checks k22stub.js, f4stub.js and the fake radio against the Python
  - for the codeplug editor: the radio's own codeplug code on the host (tests/host/cpsSim), a codeplug it stored
    and what it reads back, so site/tests/codeplug.test.mjs checks the JavaScript decoder and encoder against it

    python3 site/tests/fixtures.py OUT_DIR
"""
import collections
import json
import os
import random
import struct
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "rfoundry"))

sys.path.insert(0, os.path.join(ROOT, "site"))

from rfoundry import boards, codecmap, manifest, plan, stockfw  # noqa: E402
from rfoundrysite import repo  # noqa: E402
from rfoundry.fakedfu import synthetic_key  # noqa: E402


def codec_map_vectors(out):
	"""rfoundry's shared codec map vectors with the map normalized, as data/flash-boards.json carries maps"""
	with open(os.path.join(ROOT, "tools", "rfoundry", "tests", "codecmap_vectors.json")) as f:
		v = json.load(f)
	v["map"] = codecmap.normalize(v["map"])
	v["new_run"] = int(v["new_run"], 0)
	v["table_moves"] = {int(k, 0): int(x, 0) for k, x in v["table_moves"].items()}
	t = v["thumb"]
	t["map"] = codecmap.normalize(t["map"])
	t["new_run"], t["window_addr"] = int(t["new_run"], 0), int(t["window_addr"], 0)
	w = v["window"]
	w["map"] = codecmap.normalize(w["map"])
	w["code_run"], w["tables_run"] = int(w["code_run"], 0), int(w["tables_run"], 0)
	with open(os.path.join(out, "codecmap.json"), "w") as f:
		json.dump(v, f, indent=1)


def f4_vectors(out):
	"""stub/f4stub.py's board records, and HELLO from its FakeF4 (of the board's target) before and after each radio's
	CONFIG"""
	f4 = repo._tool("stub", "f4stub.py")
	st = f4.stubtool

	def ask(fake, op, payload=b""):
		fake.write(bytes([0x02, op, len(payload) >> 8, len(payload) & 0xFF, st.sum8(payload), 0x03]) + payload)
		r = bytes(fake.out)
		fake.out.clear()
		return {"status": r[1], "body": r[6:].hex()}

	doc = {"protocol": f4.VERSION, "records": {}, "hello": {},
	       "targets": {k: {"protocol": t.version, "rec_len": t.rec_len, "hello": t.hello.decode()}
			   for k, t in f4.TARGETS.items()}}
	for bid in f4.BOARDS:
		rec = f4.config_record(bid)
		doc["records"][bid] = rec.hex()
		target = f4.BOARDS[bid]["target"]
		fake = f4.FakeF4(b"\xff" * 0x100000, spi=b"\xff" * 0x10000 if target == "stm32f4" else None, target=target)
		doc["hello"][bid] = {"before": ask(fake, f4.OP_HELLO), "config": ask(fake, f4.OP_CONFIG, rec),
				     "after": ask(fake, f4.OP_HELLO)}
	# a profile with other wiring than any board's (f4stub.test_board), in data/flash-boards.json's shape
	tb = f4.test_board()
	doc["test_board"] = {"id": f4.TEST_BOARD, "name": tb["name"], "stub_id": tb["id"], "record": f4.record(tb).hex(),
			     "owned": [list(r) for r in tb["owned"]], "codec": list(tb["codec"]),
			     "ram_end": tb["ram_end"], "v2_wiring": f4.record(tb)[1:] == f4.V2_WIRING}
	with open(os.path.join(out, "f4-vectors.json"), "w") as f:
		json.dump(doc, f, indent=1)


def md380_like(out):
	"""A stock file whose plain text is like Thumb code, 0x00 common but not dominant, as in the MD-380 image: the column
	vote gets hundreds of key columns wrong and only the byte-pair refinement finds the key (rfoundry's
	test_derive_key_refines_a_bad_vote). Returns its fixture entry."""
	rng = random.Random(1)
	key = synthetic_key(380)
	vocab = [rng.randrange(1, 65536) for _ in range(48)] + [0]
	weights = [1.0 / (i + 1) for i in range(48)] + [1.0]
	n = 0xF2C00
	nxt = {w: rng.choices(vocab, weights, k=3) for w in vocab}
	pool = rng.choices(vocab, weights, k=n // 2)
	hw, cur = [], 0
	for i in range(n // 2):
		cur = nxt[cur][i % 3] if rng.random() < 0.6 else pool[i]
		hw.append(cur)
	plain = struct.pack("<%dH" % (n // 2), *hw)
	hdr = bytearray(stockfw.HEADER_LEN)
	hdr[:len(stockfw.MAGIC)] = stockfw.MAGIC
	struct.pack_into("<I", hdr, 0x7C, 0xFFFFFFFF)
	struct.pack_into("<II", hdr, 0x80, 0x0800C000, n)
	stream = (key * (n // len(key) + 1))[:n]
	stock = bytes(hdr) + bytes(a ^ b for a, b in zip(plain, stream)) + bytes(0x100)
	with open(os.path.join(out, "stock-md380like.bin"), "wb") as f:
		f.write(stock)
	payload = stock[stockfw.HEADER_LEN:stockfw.HEADER_LEN + n]
	vote = bytes(collections.Counter(payload[j::1024]).most_common(1)[0][0] for j in range(1024))
	return {"key": key.hex(), "derived_key": stockfw.derive_key(stock, stockfw.sha256(key)).hex(),
		"vote_wrong": sum(a != b for a, b in zip(vote, key))}


def js_profile(prof):
	"""A profile as data/flash-boards.json carries it (site/rfoundrysite/repo.py flash_boards)"""
	q = dict(prof, segments=[list(s) for s in prof["segments"]], windows=[list(w) for w in stockfw.windows(prof)])
	for k in ("code", "tables", "extra"):
		q.pop(k, None)
	return q


def stock_layouts(out, image):
	"""One synthetic stock file per codec layout of every placed profile (stockfw.same_layout: the files that put the
	same codec at the same addresses count once), and what rfoundry makes of it: the codec placed, the descriptor's
	fields and the merge plan, for stocklayouts.test.mjs. Also every real profile's readout name (layout_name)."""
	seen, docs = set(), []
	for i, (sha, real) in enumerate(stockfw.PROFILES.items()):
		group = stockfw.same_layout(real)
		if not real.get("placement") or id(group[0]) in seen:
			continue
		seen.add(id(group[0]))
		key = synthetic_key(1000 + i)
		stock, profiles, _, _ = stockfw.build_synthetic_stock(key, random.Random(i), sha)
		(ssha, prof), = profiles.items()
		got, segs = stockfw.extract(stock, key, profiles)
		board = boards.get(prof["board"])
		merge = plan.make_plan(board, [(board.app_base, image)], plan.MERGE, stockfw.codec_segments(prof, segs),
				       board.merge_windows(prof))
		desc = segs[-1][1]
		w = struct.unpack_from("<%dI" % (7 + 3 * stockfw.DESC_WINDOWS), desc)
		name = "layout-%s%s.bin" % (sha[:8], sha[64:].replace("@", "-"))	# "<sha>@<board>" too
		with open(os.path.join(out, name), "wb") as f:
			f.write(stock)
		docs.append({"file": name, "real_sha256": sha, "stock_sha256": ssha, "key": key.hex(), "profile": js_profile(prof),
			     "versions": [p["version"] for p in group],
			     "placed": [[a, stockfw.sha256(d), len(d)] for a, d in segs],
			     "descriptor": {"tag": w[2], "code": list(w[3:6]),
					    "tables": [list(w[7 + 3 * k:10 + 3 * k]) for k in range(w[6])]},
			     "merge_windows": [list(x) for x in board.merge_windows(prof)],
			     "merge": merge.describe()})
	names = {sha: stockfw.layout_name(p) for sha, p in stockfw.PROFILES.items()}
	return {"files": docs, "names": names}


def flash_readout(out, rng, sha=None, name="mduv380"):
	"""A synthetic MD-UV380 stock file (default the first build, V19.26), and a read of the internal flash of a radio
	running it (the application decrypted at 0x0800C000, as stockfw.from_flash takes it): what stockfw.js fromFlash must
	find, and the codec it must give, as rfoundry places it. Returns the fixture entry."""
	key = synthetic_key(380)
	sha = sha or next(h for h, p in stockfw.PROFILES.items() if p["board"] == "mduv380")
	stock, profiles, _, _ = stockfw.build_synthetic_stock(key, rng, sha)
	(ssha, prof), = profiles.items()
	segs = stockfw.parse_container(stock)
	flash = bytearray(b"\xFF" * (stockfw.FLASH_END - stockfw.FLASH_BASE))
	app = segs[-1]
	flash[app[0] - stockfw.FLASH_BASE:app[0] - stockfw.FLASH_BASE + app[1]] = stockfw.decrypt(
		stock, stockfw.app_file_offset(segs, app[0]), app[1], key)
	got, codec = stockfw.from_flash(bytes(flash), profiles=profiles)
	assert got is prof
	with open(os.path.join(out, "flash-%s.bin" % name), "wb") as f:
		f.write(flash)
	with open(os.path.join(out, "stock-%s.bin" % name), "wb") as f:
		f.write(stock)
	q = dict(prof, segments=[list(x) for x in prof["segments"]], windows=[list(w) for w in stockfw.windows(prof)])
	for k in ("code", "tables", "extra"):
		q.pop(k, None)
	return {"key": key.hex(), "stock_sha256": ssha, "profile": q,
		"placed": [[a, stockfw.sha256(d), len(d)] for a, d in codec]}


def no_codec(out, rng):
	"""A plain application image standing in for a file known to hold no codec (stockfw.NO_CODEC_FILES; the real one
	is never in the repository): registered under its own SHA-256 with the first entry's text, and the message
	rfoundry gives for it, which the flasher must give too. Returns the fixture entry."""
	from unittest import mock
	data = bytes(rng.getrandbits(8) for _ in range(96 * 1024))
	sha = stockfw.sha256(data)
	real = next(iter(stockfw.NO_CODEC_FILES))
	with mock.patch.dict(stockfw.NO_CODEC_FILES, {sha: stockfw.NO_CODEC_FILES[real]}):
		msg = stockfw.no_codec(data)
		try:
			stockfw.find_profile(data)
			raise AssertionError("a file without a codec was taken")
		except stockfw.StockError as e:
			assert str(e) == msg
	assert stockfw.from_flash(data) is None
	with open(os.path.join(out, "nocodec.bin"), "wb") as f:
		f.write(data)
	return {"sha256": sha, "real_sha256": real, "message": msg}


def anytone(out):
	"""The AnyTone update mode's frames and the bytes rfoundry's anytone.Radio sends to its FakeRadio for a small
	write, so anytone.js is checked byte for byte against the Python (site/tests/anytone.test.mjs)"""
	from rfoundry import anytone as at

	class Rec(at.FakeRadio):
		def __init__(self, **k):
			super().__init__(**k)
			self.sent = b""

		def write(self, b):
			self.sent += bytes(b)
			super().write(b)
	data = bytes(random.Random(578).getrandbits(8) for _ in range(200))
	fake = Rec(nak_every=3)
	r = at.Radio(fake, log=lambda m: None, timeout=0.01)
	r.hello()
	ident = r.identify()
	r.write(0x08006000, data)
	# the radio's PC mode: a read of 40 bytes across a record the fake holds, then END
	pc = Rec(memory={0x02600008: data[:24]})
	p = at.Program(pc, log=lambda m: None, timeout=0.01)
	p.hello()
	got = p.read(0x02600000, 40)
	p.end()
	doc = {"frames": [[a, c.hex(), at.frame(a, c).hex()] for a, c in
			  ((0x08006000, b"\x01\x02"), (0xFFFFFFE0, b"\xff" * 32), (0x0800C000, bytes(range(32))))],
	       "data": data.hex(), "addr": 0x08006000, "host": fake.sent.hex(), "identify": list(ident), "model": fake.model,
	       "program": {"addr": 0x02600000, "n": 40, "memory": [0x02600008, data[:24].hex()], "host": pc.sent.hex(),
			   "read": got.hex(),
			   "replies": [[a, d.hex(), at.read_reply(a, d).hex()] for a, d in ((0x02540000, b"\x01\x02"),
											 (0xFFFFFFF0, bytes(range(16))))]}}
	with open(os.path.join(out, "anytone.json"), "w") as f:
		json.dump(doc, f, indent=1)


def main(out):
	os.makedirs(out, exist_ok=True)
	codec_map_vectors(out)
	f4_vectors(out)
	rng = random.Random(42)
	key = synthetic_key(1701)
	stock, profiles, code, tables = stockfw.build_synthetic_stock(key, rng)
	(sha, prof), = profiles.items()
	board = boards.get("dm1701")
	image = bytes(rng.getrandbits(8) for _ in range(150 * 1024 + 123))
	_, codec = stockfw.extract(stock, key, profiles)
	keep = plan.make_plan(board, [(board.app_base, image)], plan.KEEP)
	merge = plan.make_plan(board, [(board.app_base, image)], plan.MERGE, stockfw.codec_segments(prof, codec),
			       board.merge_windows(prof))
	m = manifest.generate(board, image, "v0.0.0-test", "ab" * 20, features="FM,DMR")
	with open(os.path.join(out, "stock.bin"), "wb") as f:
		f.write(stock)
	with open(os.path.join(out, "image.bin"), "wb") as f:
		f.write(image)
	doc = {
		"key": key.hex(),
		"stock_sha256": sha,
		"profile": dict(prof, segments=[list(s) for s in prof["segments"]],
				windows=[list(w) for w in stockfw.windows(prof)]),
		"derived_key": stockfw.derive_key(stock, stockfw.sha256(key)).hex(),
		"keep": keep.describe(),
		"merge": merge.describe(),
		"manifest": m,
		# the codec as the merge places it (code moved, tables cut, descriptor): what stockfw.js must give
		"placed": [[a, stockfw.sha256(d), len(d)] for a, d in codec],
		"md380like": md380_like(out),
		"readout": flash_readout(out, random.Random(380)),
		# RT3S V219.60: the code doesn't fit after its tables, so it goes to the start of sector 10, below them
		"readout_v21960": flash_readout(out, random.Random(21960),
						"447ed4e09482c45661cd6e4c83d1e9f777463993ab7dd48b0e0597bb14f519ee", "rt3s-v21960"),
		"no_codec": no_codec(out, random.Random(1702)),
		"layouts": stock_layouts(out, image),
	}
	for k in ("code", "tables", "extra"):
		doc["profile"].pop(k, None)
	with open(os.path.join(out, "fixtures.json"), "w") as f:
		json.dump(doc, f, indent=1)
	# the site's data files the flasher reads (what site/build.py writes to data/)
	feats = repo.features()
	variants = repo.variants()
	radios, _ = repo.boards([f["name"] for f in feats], [v["id"] for v in variants])
	# the synthetic codecs' maps go into the flash-boards data, as a real build's would (docs/spec/codec-placement.md)
	test_maps = {**c7000(out, rng), **db25d(out, rng), **gd88(out, rng)}
	hid(out)
	k22(out)
	bfloader(out)
	anytone(out)
	codeplug(out)
	fb = repo.flash_boards()
	fb["codec_maps"].update(test_maps)
	fb["c7000"]["codec_maps"].update(test_maps)
	for name, obj in (("c7000-stub.json", repo.c7000_stub()), ("f4-stub.json", repo.f4_stub()), ("flash-boards.json", fb), ("features.json", {"features": feats, "reported": repo.reported_features()}),
			  ("variants.json", {"variants": variants}), ("radios.json", {"radios": radios})):
		with open(os.path.join(out, name), "w") as f:
			json.dump(obj, f)


def c7000(out, rng):
	import struct
	import zlib
	st, dc = repo._tool("stub", "stubtool.py"), repo._tool("tools", "hrc7000_codec.py")
	sector = bytes(rng.choice(b"RadioFoundry flash  \x00\xff") for _ in range(st.SECTOR))
	real = next(p for p in dc.PROFILES.values() if p["board"] == "dm1801pro")
	dump = bytearray(rng.getrandbits(8) for _ in range(dc.PROGMEM_SIZE))
	code = bytearray(rng.getrandbits(8) for _ in range(real["code"][1]))
	struct.pack_into("<2I", code, 0, *dc.CODEC_SIG)
	tables = bytes(rng.getrandbits(8) for _ in range(real["tables"][1]))
	dump[0xB1234:0xB1234 + len(code)] = code
	dump[0x60010:0x60010 + len(tables)] = tables
	prof = dict(real, code_sha256=dc.sha256(bytes(code)), tables_sha256=dc.sha256(tables),
		    tables_head_crc=zlib.crc32(tables[:64]))
	found = dc.locate(bytes(dump), {prof["code_sha256"]: prof}, "dm1801pro")
	image = bytes(rng.getrandbits(8) for _ in range(300 * 1024 + 5))
	maps = dc.synthetic_map(found, bytes(code))
	merged = dc.merge(image, found, *dc.carve(bytes(dump), found), maps)
	univ = st.stub_univ_image()
	for name, data in (("lz4_plain.bin", sector), ("lz4_block.bin", st.lz4_encode(sector)), ("c7000_progmem.bin", dump),
			   ("c7000_image.bin", image), ("c7000_merged.bin", merged),
			   # the stub image as stubtool patches it for the GD-88's two SoCs
			   ("c7000_stub_gd88.bin", st.univ_for_board(univ, st.C7_BOARDS["gd88"])),
			   ("c7000_stub_gd88b.bin", st.univ_for_board(univ, st.C7_BOARDS["gd88b"]))):
		with open(os.path.join(out, name), "wb") as f:
			f.write(data)
	doc = {"profile": {"name": "synthetic", "board": "dm1801pro", "tag": prof["tag"], "code_len": len(code), "run": prof["code"][2],
			   "code_sha256": prof["code_sha256"], "tables_len": len(tables), "tables_ram": prof["tables"][2],
			   "tables_sha256": prof["tables_sha256"], "tables_head_crc": prof["tables_head_crc"],
			   "entries": [prof["entries"][k] for k in dc.ENTRIES], "stock_file": None},
	       "found": {"code": found["code"][0] - dc.PROGMEM_BASE, "tables": found["tables"][0] - dc.PROGMEM_BASE}}
	# a slot (hrc7000_codec.test_slot: a synthetic DB25-D codec with a map), the code window it was made for
	slot2, windows, moved_crc, m = dc.test_slot()
	with open(os.path.join(out, "c7000_slot_v2.bin"), "wb") as f:
		f.write(slot2)
	run_lo, run_hi = struct.unpack_from("<2I", windows, 0)
	doc["v2"] = {"map": m, "run": [run_lo, run_hi], "moved_crc": moved_crc}
	with open(os.path.join(out, "c7000.json"), "w") as f:
		json.dump(doc, f, indent=1)
	return maps


def db25d(out, rng):
	"""The DB25-D's plain stock image (no header, no container), a synthetic one with the real profile's addresses, and
	the merged image hrc7000_codec.merge() builds from it. With RFOUNDRY_DB25D_STOCK=<one of the real 018 files> the expected
	result for that file is made as well, so the JavaScript can be checked on the real bytes (never kept in the repo)."""
	import struct
	dc = repo._tool("tools", "hrc7000_codec.py")
	real = dc.PROFILES["341536cbac0c1b2471f8198ebc456946e5fe026d96d153df14d6aa5566304f8b"]
	plain = bytearray(rng.getrandbits(8) for _ in range(real["size"]))
	caddr, clen, _ = real["code"]
	taddr, tlen, _ = real["tables"]
	struct.pack_into("<2I", plain, dc.file_offset(caddr, 0), *dc.CODEC_SIG)
	plain = bytes(plain)
	prof = dict(real)
	found, code, tables = dc.extract(plain, {dc.sha256(plain): prof}, board="db25d")
	image = bytes(rng.getrandbits(8) for _ in range(0x1000 + 20000))
	maps = dc.synthetic_map(found, code)
	merged = dc.merge(image, found, code, tables, maps)
	files = {"db25d_stock.bin": plain, "db25d_image.bin": image, "db25d_merged.bin": merged}
	doc = {"sha256": dc.sha256(plain), "size": len(plain), "code": caddr, "tables": taddr, "real": None}
	path = os.environ.get("RFOUNDRY_DB25D_STOCK")
	if path:
		with open(path, "rb") as f:
			data = f.read()
		p, c, t = dc.extract(data, board="db25d")
		files["db25d_real_slot.bin"] = dc.slot_bytes(p, c, t)
		doc["real"] = {"path": os.path.abspath(path), "name": p["name"]}
	for name, data in files.items():
		with open(os.path.join(out, name), "wb") as f:
			f.write(data)
	with open(os.path.join(out, "db25d.json"), "w") as f:
		json.dump(doc, f, indent=1)
	return maps


def hid(out):
	"""The USB HID update file round: a synthetic stock file (tools/rfoundry/tests: test_k22fcodec.synthetic,
	test_hidflash.make_update_file), an application image, the update file rfoundry writes with the codec merged and
	without it, the placed codec's CRC-32s and descriptor, and the frames the updater sends the model loader. With
	RFOUNDRY_SGL_STOCK=<a real stock update file> the expected result for that file is made as well (never kept in the repo)."""
	import hashlib
	sys.path.insert(0, os.path.join(ROOT, "tools", "rfoundry", "tests"))
	try:
		import test_k22fcodec as tc
		import test_hidflash as tf
	finally:
		sys.path.pop(0)
	from rfoundry import hidboot as gb, k22fcodec as gc, updatefile as uf
	sha = lambda b: hashlib.sha256(bytes(b)).hexdigest()
	stock, spec = tc.synthetic(random.Random(77))
	donor = tf.make_update_file(stock)
	app = bytes(random.Random(9).getrandbits(8) for _ in range(20000))
	tag = 0x1234
	pk = gc.pack(stock, spec)
	merged = gc.merge(app, pk, tag)
	sgl = uf.pack(merged, donor)
	keep = uf.pack(app, donor)
	u = uf.UpdateFile(sgl)
	fake = gb.FakeBootloader(u)
	frames = []

	class Recorder:
		def write(self, report):
			frames.append(bytes(report))
			fake.write(report)

		def read(self, timeout_s):
			return fake.read(timeout_s)
	gb.Updater(Recorder(), sleep=lambda s: None).flash(u)
	if fake.received() != u.body[:u.length]:
		raise SystemExit("hid fixture: the model loader received something else than the body")
	d = uf.UpdateFile(donor)
	doc = {
		"spec": dict(spec, words=[list(w) for w in spec["words"]], branches=[list(b) for b in spec["branches"]]),
		"tag": tag,
		"info": {"start": d.start, "length": d.length, "company": d.company.hex(), "model": d.model.hex(),
			 "version": d.version.hex(), "tag": d.tag.hex(), "addr_width": d.addr_width, "len_width": d.len_width,
			 "block_size": d.block_size, "use_fprog": d.use_fprog, "send_tag": d.send_tag, "room": d.room,
			 "label": d.label(), "pad": d.pad, "info_at": d.info_at},
		"unpacked_sha256": sha(uf.unpack(donor)),
		"stock_sha256": sha(stock),
		"placed": {"main_new": pk.main_new, "low_new": pk.low_new, "code_len": len(pk.code), "code_crc": gc.crc32(pk.code),
			   "tab_crc": gc.crc32(pk.tab), "descriptor": pk.descriptor(tag).hex()},
		"merged_sha256": sha(merged), "merged_len": len(merged),
		"out_sha256": sha(sgl), "keep_sha256": sha(keep),
		"frames": {"count": len(frames), "sha256": sha(b"".join(frames)), "head": [f.hex() for f in frames[:12]],
			   "tail": [f.hex() for f in frames[-3:]]},
		"real": None,
	}
	files = {"hid_donor.sgl": donor, "hid_app.bin": app, "hid_out.sgl": sgl}
	path = os.environ.get("RFOUNDRY_SGL_STOCK")
	if path:
		with open(path, "rb") as f:
			real = f.read()
		ru = uf.UpdateFile(real)
		flat = uf.unpack(ru)
		rspec = gc.find_spec(flat)
		out_real = uf.pack(gc.merge(app, gc.pack(flat, rspec)) if rspec else app, ru)
		doc["real"] = {"path": os.path.abspath(path), "label": ru.label(), "profile": rspec and rspec["profile"],
			       "out_sha256": sha(out_real)}
	for name, data in files.items():
		with open(os.path.join(out, name), "wb") as f:
			f.write(data)
	with open(os.path.join(out, "hid.json"), "w") as f:
		json.dump(doc, f, indent=1)


def k22(out):
	"""stub/f4stub.py on the K22F target: a board's record, HELLO from its fake stub before and after CONFIG (and a refused
	record), and installs on a simulated flash: what the tool erases and the flash it leaves"""
	import hashlib
	import tempfile
	f4 = repo._tool("stub", "f4stub.py")
	t = f4.TARGETS["k22f"]
	sha = lambda b: hashlib.sha256(bytes(b)).hexdigest()

	def ask(fake, op, payload=b""):
		fake.write(bytes([0x02, op, len(payload) >> 8, len(payload) & 0xFF, f4.stubtool.sum8(payload), 0x03]) + payload)
		r = bytes(fake.out)
		fake.out.clear()
		return {"status": r[1], "body": r[6:].hex()}

	bid = next(k for k, b in f4.BOARDS.items() if b["target"] == "k22f")	# the board the fixture installs on: the target's first
	b = f4.BOARDS[bid]
	base, rec = b["boot_end"], f4.config_record(bid)
	bad = bytearray(rec)
	bad[4:8] = (0).to_bytes(4, "big")		# an application base in the first sector
	fake = f4.FakeF4(b"\xff" * 0x80000, flash_kb=512, spi=b"\xff" * 0x200000, target="k22f")
	doc = {"board": bid, "record": rec.hex(), "hello": {"before": ask(fake, f4.OP_HELLO), "refused": ask(fake, f4.OP_CONFIG, bytes(bad)),
					      "erase_before": ask(fake, f4.OP_ERASE, bytes([9]) + t.magic.to_bytes(4, "big")),
					      "config": ask(fake, f4.OP_CONFIG, rec), "after": ask(fake, f4.OP_HELLO)}}
	rnd = random.Random(22)
	flash = bytearray(rnd.getrandbits(8) for _ in range(0x80000))
	app = bytearray(rnd.getrandbits(8) for _ in range(300000))
	app[:4] = (0x2000FEF0).to_bytes(4, "little")
	merged = bytearray(b"\xff" * (b["codec_image_end"] - base))
	merged[:len(app) - 5000] = app[:-5000]
	merged[b["codec"][0] - base:] = bytes(rnd.getrandbits(8) for _ in range(b["codec_image_end"] - b["codec"][0]))
	files = {"k22_flash.bin": bytes(flash), "k22_app.bin": bytes(app), "k22_merged.bin": bytes(merged)}
	for name, data in files.items():
		with open(os.path.join(out, name), "wb") as f:
			f.write(data)
	fake = f4.FakeF4(bytes(flash), flash_kb=512, target="k22f")
	radio = f4.F4Radio(fake, log=lambda *a: None)
	radio.hello()
	radio.configure(bid)
	doc["installs"] = []
	with tempfile.TemporaryDirectory(prefix="rfoundry-k22-fixture-") as tmp:
		for name in ("k22_app.bin", "k22_merged.bin"):
			fake.erased = []
			segs = f4.load_segments(os.path.join(out, name), bid)
			nw, nk = radio.write_image(bid, segs, backup_dir=tmp)
			doc["installs"].append({"image": name, "segments": [[a, len(d), sha(d)] for a, d in segs], "erased": fake.erased,
					       "written": nw, "same": nk, "flash_sha256": sha(fake.flash)})
	with open(os.path.join(out, "k22.json"), "w") as f:
		json.dump(doc, f, indent=1)


def gd88(out, rng):
	"""The GD-88: a synthetic A file (plain, A's 021 profile's addresses, random codec bytes) and the slots
	hrc7000_codec.py merges from it for SoC A (gd88) and SoC B (gd88b, which runs A's codec, [codec] from): the two must
	be the same bytes, and the web flasher's the same again."""
	import struct
	dc = repo._tool("tools", "hrc7000_codec.py")
	real = next(p for p in dc.PROFILES.values() if p["board"] == "gd88" and p["tag"] == 2501)
	(caddr, clen, _), (taddr, tlen, _) = real["code"], real["tables"]
	plain = bytearray(rng.getrandbits(8) for _ in range(real["size"]))
	struct.pack_into("<2I", plain, dc.file_offset(caddr, 0), *dc.CODEC_SIG)
	plain = bytes(plain)
	code = plain[dc.file_offset(caddr, 0):dc.file_offset(caddr, 0) + clen]
	tables = plain[dc.file_offset(taddr, 0):dc.file_offset(taddr, 0) + tlen]
	prof = dict(real, code_sha256=dc.sha256(code), tables_sha256=dc.sha256(tables))
	maps = dc.synthetic_map(prof, code)
	slots = {}
	for board in ("gd88", "gd88b"):
		found, c, t = dc.extract(plain, {dc.sha256(plain): prof}, board=board)
		slots[board] = dc.slot_bytes(found, c, t, maps)
	assert slots["gd88"] == slots["gd88b"], "A's codec packs the same for both SoCs"
	for name, data in (("gd88a_stock.bin", plain), ("gd88_slot.bin", slots["gd88"]), ("gd88b_slot.bin", slots["gd88b"])):
		with open(os.path.join(out, name), "wb") as f:
			f.write(data)
	with open(os.path.join(out, "gd88.json"), "w") as f:
		json.dump({"sha256": dc.sha256(plain), "tag": real["tag"], "code_sha256": prof["code_sha256"],
			   "tables_sha256": prof["tables_sha256"]}, f, indent=1)
	return maps


def bfloader(out):
	"""serial_loader's Flasher writing a 261-block image to its FakeBootloader, every byte it sent recorded"""
	sl = repo._tool("tools", "serial_loader.py")

	class Recorded(sl.FakeBootloader):
		def __init__(self, *a, **k):
			super().__init__(*a, **k)
			self.sent = bytearray()

		def write(self, b):
			self.sent += b
			super().write(b)

	model = next(m for m in sl.MODELS.values() if m.codec_slot)	# any radio on this loader: the framing is the same
	raw = bytes((i * 31 + (i >> 10)) & 0xFF for i in range(260 * 1024 + 517))
	corrupt = [3, 255, 0]
	fake = Recorded(model, corrupt=set(corrupt))
	name = "rfoundry_%s_codec.bin" % model.id
	sl.Flasher(fake, log=lambda *a: None, step_timeout=0.2, quiet=0.02, model=model).flash(raw, name)
	assert not fake.errors and fake.image() == raw and fake.refused == fake.restarts == len(corrupt)
	for n, data in (("bfloader_image.bin", raw), ("bfloader_host.bin", bytes(fake.sent))):
		with open(os.path.join(out, n), "wb") as f:
			f.write(data)
	with open(os.path.join(out, "bfloader.json"), "w") as f:
		json.dump({"board": model.id, "id": model.tag, "name": name, "corrupt": corrupt, "refused": fake.refused,
			   "blocks": len(fake.blocks), "header": list(fake.header)}, f, indent=1)


def codeplug(out):
	host = os.path.join(ROOT, "tests", "host")
	subprocess.run(["make", "-s", "-C", host, "cpsSim"], check=True)
	sim = os.path.join(host, "cpsSim")
	image = os.path.join(out, "codeplug_sim.bin")
	subprocess.run([sim, "--populate", "--dump", image], stdin=subprocess.DEVNULL, check=True)
	detail = subprocess.run([sim, "--image", image, "--detail"], capture_output=True, text=True, check=True).stdout
	with open(os.path.join(out, "codeplug.json"), "w") as f:
		json.dump({"cpssim": sim, "detail": detail}, f, indent=1)


if __name__ == "__main__":
	main(sys.argv[1])
