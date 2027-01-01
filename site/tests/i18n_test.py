# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The site's string catalogs (docs/dev/website.md "Translating"): the check every catalog must pass
(site/rfoundrysite/i18n.py check), plural forms, and a whole build with a second language made up for the test.
Needs site/requirements.txt (tools/ci.sh runs it with the site build's Python).

    python3 site/tests/i18n_test.py
"""
import contextlib
import importlib.util
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from rfoundrysite import build, i18n, repo  # noqa: E402

EN = repo.path("site", "i18n", "en.json")


def catalogs(tmp, extra, languages=None, raw=None):
	"""site/i18n in tmp: the real en.json, a test language "es" with the keys in extra (or the text raw)."""
	shutil.copy(EN, os.path.join(tmp, "en.json"))
	langs = languages or [{"code": "en", "name": "English", "dir": "ltr", "locale": "en-US"},
			      {"code": "es", "name": "Español", "dir": "ltr", "locale": "es-ES"}]
	with open(os.path.join(tmp, "languages.json"), "w", encoding="utf-8") as f:
		json.dump({"default": "en", "languages": langs}, f)
	with open(os.path.join(tmp, "es.json"), "w", encoding="utf-8") as f:
		f.write(raw if raw is not None else json.dumps(extra, ensure_ascii=False))
	return tmp


class Check(unittest.TestCase):
	def problems(self, extra=None, **kw):
		with tempfile.TemporaryDirectory() as tmp:
			return i18n.check(catalogs(tmp, extra or {}, **kw))

	def test_repository_catalogs_pass(self):
		self.assertEqual(i18n.check(), [])
		self.assertEqual(i18n.missing(), [])	# every language complete: a pull request leaves none

	def test_missing_keys_listed(self):
		with tempfile.TemporaryDirectory() as tmp:
			catalogs(tmp, {"nav.radios": "Radios"})
			out = i18n.missing(tmp)
		self.assertEqual(len(out), 1)
		self.assertRegex(out[0], r"^site/i18n/es\.json: \d+ key\(s\) not translated: ")
		self.assertNotIn("nav.radios,", out[0])
		with tempfile.TemporaryDirectory() as tmp:
			with open(EN, encoding="utf-8") as f:
				full = {k: v for k, v in json.load(f).items() if not k.startswith("_")}
			# a plural family needs only .other (a language may have other forms than English)
			self.assertEqual(i18n.missing(catalogs(tmp, {k: v for k, v in full.items() if not k.endswith(".one")})), [])

	def test_good_translation_passes(self):
		self.assertEqual(self.problems({"_about": "x", "nav.radios": "Radios", "screens.count.one": "una captura · {display}",
						"screens.count.other": "{n} capturas · {display}",
						"screens.count.many": "{n} de capturas · {display}"}), [])

	def test_unknown_key(self):
		p = self.problems({"nav.nothing": "x"})
		self.assertEqual(len(p), 1)
		self.assertIn("nav.nothing: not in en.json", p[0])

	def test_plural_of_a_plain_key_is_refused(self):
		p = self.problems({"nav.radios.one": "Radio"})
		self.assertIn("add the plural forms there first", p[0])

	def test_placeholders_kept(self):
		self.assertIn("placeholders", self.problems({"radio.description": "Una radio"})[0])
		self.assertIn("placeholders", self.problems({"radio.description": "{name} {extra}"})[0])
		# the count's form for one may leave the number out, the others may not
		self.assertEqual(self.problems({"screens.count.one": "una · {display}"}), [])
		self.assertIn("placeholders", self.problems({"screens.count.other": "capturas · {display}"})[0])

	def test_html_tags_kept(self):
		with tempfile.TemporaryDirectory() as tmp:
			catalogs(tmp, {})
			p = os.path.join(tmp, "en.json")
			with open(p, encoding="utf-8") as f:
				en = json.load(f)
			en["test.tagged"] = "Press <b>Start</b> at <radio address>"
			with open(p, "w", encoding="utf-8") as f:
				json.dump(en, f)
			with open(os.path.join(tmp, "es.json"), "w", encoding="utf-8") as f:
				json.dump({"test.tagged": "Pulse Iniciar en <dirección>"}, f)
			self.assertIn("HTML tags", i18n.check(tmp)[0])
			with open(os.path.join(tmp, "es.json"), "w", encoding="utf-8") as f:
				json.dump({"test.tagged": "Pulse <b>Iniciar</b> en <dirección de la radio>"}, f)
			self.assertEqual(i18n.check(tmp), [])

	def test_bad_json_and_duplicates(self):
		self.assertIn("es.json", self.problems(raw="{\"nav.radios\": ")[0])
		self.assertIn("duplicate keys: nav.radios", self.problems(raw='{"nav.radios": "a", "nav.radios": "b"}')[0])
		self.assertIn("not a string", self.problems({"nav.radios": 3})[0])

	def test_languages_file(self):
		p = self.problems(languages=[{"code": "en", "name": "English"}, {"code": "Spanish", "name": "Español"}])
		self.assertTrue(any("needs a code" in x for x in p), p)

	def validate(self, languages, **files):
		"""Run both checks on small JSON fixtures without filling in missing files."""
		with tempfile.TemporaryDirectory() as tmp:
			for name, data in dict(files, languages=languages).items():
				with open(os.path.join(tmp, name + ".json"), "w", encoding="utf-8") as f:
					json.dump(data, f)
			return i18n.check(tmp), i18n.missing(tmp)

	def test_malformed_catalogs(self):
		en, es = {"code": "en", "name": "English"}, {"code": "es", "name": "Español"}
		one, two = {"default": "en", "languages": [en]}, {"default": "en", "languages": [en, es]}
		self.assertEqual(self.validate(one, en={"_about": ["x"], "label": "Hello"}), ([], []))
		for bad in ([], None, 7, "x"):
			for name, meta, files in (("languages", bad, {}), ("en", one, {"en": bad}), ("es", two, {"en": {}, "es": bad})):
				with self.subTest(file=name, value=bad):
					errors, missing = self.validate(meta, **files)
					self.assertEqual(len(errors), 1)
					self.assertIn(name + ".json", errors[0])
					self.assertIn("object", errors[0])
					self.assertEqual(missing, [])
		for bad in (7, None, ["x"], {"x": "y"}):
			with self.subTest(label=bad):
				self.assertEqual(self.validate(two, en={"label": bad}, es={"label": "Hola"}),
						 (["site/i18n/en.json label: not a string"], []))

	def test_malformed_languages(self):
		en = {"code": "en", "name": "English"}
		for meta in ({}, {"default": "en"}, {"default": "en", "languages": None}, {"default": "en", "languages": {}}):
			with self.subTest(meta=meta):
				errors, missing = self.validate(meta)
				self.assertEqual(len(errors), 1)
				self.assertIn("languages.json", errors[0])
				self.assertIn("array" if meta else "default", errors[0])
				self.assertEqual(missing, [])
		for bad in (None, "es", ["es"], {"code": 7}, {"code": ["es"]}, {"name": "x"}, {"code": "es", "name": 7}, {"code": "es", "name": ""},
			    {"code": "es", "name": "Español", "dir": "down"}):
			with self.subTest(entry=bad):
				errors, missing = self.validate({"default": "en", "languages": [en, bad]}, en={})
				self.assertEqual(len(errors), 1)
				self.assertIn("languages[1]", errors[0])
				self.assertEqual(missing, [])
		self.assertEqual(self.validate({"default": "en", "languages": [en, {"code": "ar", "name": "x", "dir": "rtl"}]}, en={}, ar={}), ([], []))
		for bad in (None, 7, ["en"], "", "fr"):
			with self.subTest(default=bad):
				errors, missing = self.validate({"default": bad, "languages": [en]}, en={})
				self.assertEqual(len(errors), 1)
				self.assertIn("default", errors[0])
				self.assertEqual(missing, [])

	def test_missing_default(self):
		errors, _ = self.validate({"default": "en", "languages": []})
		self.assertEqual(len(errors), 1)
		self.assertIn("default 'en'", errors[0])
		# every entry malformed: only those are reported, since one of them may be the default's
		errors, _ = self.validate({"default": "en", "languages": [{"code": "en"}]})
		self.assertEqual(len(errors), 1)
		self.assertIn("languages[0]", errors[0])

	def test_missing_default_with_bad_sibling(self):
		errors, missing = self.validate({"default": "fr", "languages": [{"code": "en", "name": "English"}, None]})
		self.assertEqual(len(errors), 2)
		self.assertIn("languages[1]", errors[0])
		self.assertIn("default", errors[1])
		self.assertIn("fr", errors[1])
		self.assertEqual(missing, [])

	def test_repeated_language_codes(self):
		en, es = {"code": "en", "name": "English"}, {"code": "es", "name": "Español"}
		for lang in (en, es):
			with self.subTest(code=lang["code"]):
				meta = {"default": "en", "languages": [en, es, lang, lang]}
				errors, missing = self.validate(meta, en={"title": "Hello"}, es={})
				self.assertEqual(len(errors), 1)
				self.assertIn("duplicate language code " + lang["code"], errors[0])
				self.assertEqual(missing, ["site/i18n/es.json: 1 key(s) not translated: title"])
				errors, missing = self.validate(meta, en={}, es=[])
				self.assertEqual(len(errors), 2)
				self.assertIn("es.json", errors[1])
				self.assertEqual(missing, [])

	def test_command(self):
		en = [{"code": "en", "name": "English"}]
		for languages, catalog, problem in ((en, [], "en.json: not an object"), (en, {"label": 7}, "en.json label: not a string"),
						    (None, {}, "languages.json: languages must be an array"), (en, {"label": "Hello"}, None)):
			with self.subTest(languages=languages, catalog=catalog), tempfile.TemporaryDirectory() as tmp:
				for name, data in (("languages", {"default": "en", "languages": languages}), ("en", catalog)):
					with open(os.path.join(tmp, name + ".json"), "w", encoding="utf-8") as f:
						json.dump(data, f)
				p = subprocess.run([sys.executable, "-m", "rfoundrysite.i18n", tmp], cwd=repo.path("site"),
						   capture_output=True, text=True, timeout=30)
				self.assertEqual(p.stderr, "")
				self.assertEqual(p.returncode, 1 if problem else 0)
				lines = p.stdout.splitlines()
				self.assertEqual(len(lines), 2 if problem else 1)	# the problem, then the summary
				if problem:
					self.assertIn(problem, lines[0])

	def test_bad_source_text_does_not_hide_other_problems(self):
		meta = {"default": "en", "languages": [{"code": "en", "name": "English"}, {"code": "es", "name": "Español"}]}
		errors, missing = self.validate(meta, en={"bad": 7, "good": "{n}", "title": "Hello", "x.one": "one", "x.other": None},
						es={"good": "sin número"})
		self.assertEqual(len(errors), 3)
		self.assertIn("en.json bad: not a string", errors[0])
		self.assertIn("en.json x.other: not a string", errors[1])
		self.assertIn("es.json good: placeholders", errors[2])
		self.assertEqual(missing, ["site/i18n/es.json: 1 key(s) not translated: title"])

	def test_unreadable_file_is_reported_once(self):
		for name in ("languages", "en", "es"):
			for data in (b"{", b'{"x": "a", "x": "b"}', b'{"x": "\xff"}', None):
				with self.subTest(file=name, data=data), tempfile.TemporaryDirectory() as tmp:
					catalogs(tmp, {})
					path = os.path.join(tmp, name + ".json")
					os.remove(path)
					if data is not None:
						with open(path, "wb") as f:
							f.write(data)
					errors = i18n.check(tmp)
					self.assertEqual(len(errors), 1)
					self.assertIn(name + ".json", errors[0])
					self.assertEqual(i18n.missing(tmp), [])

	def test_overrides_and_locale(self):
		meta = {"default": "en", "languages": [{"code": "en", "name": "English", "locale": "en-US"}, {"code": "es", "name": "Español"}]}
		self.assertEqual(self.validate(meta, en={}, es={}, **{"es.overrides": {"_about": 1, "feature.FM.title": "FM"}}), ([], []))
		for bad, problem in (([], "es.overrides.json: not an object"),
				     ({"feature.FM.title": 7}, "es.overrides.json feature.FM.title: not a string")):
			with self.subTest(overrides=bad):
				errors, missing = self.validate(meta, en={}, es={}, **{"es.overrides": bad})
				self.assertEqual(len(errors), 1)
				self.assertIn(problem, errors[0])
				self.assertEqual(missing, [])
		for bad in (7, None):
			with self.subTest(locale=bad):
				errors, missing = self.validate({"default": "en", "languages": [{"code": "en", "name": "English", "locale": bad}]}, en={})
				self.assertEqual(len(errors), 1)
				self.assertIn("languages[0] locale", errors[0])

	def test_strict_build_stops_at_a_catalog_problem(self):
		def site(strict, extra):
			with tempfile.TemporaryDirectory() as tmp:
				return build.Site(os.path.join(tmp, "site"), "https://github.com/o/r", "main", strict=strict,
						  log=lambda *a: None, i18n_dir=catalogs(tmp, extra))

		self.assertEqual(site(True, {}).warnings, [])
		for extra, problem in (([], "es.json: not an object"), ({"nav.radios": 7}, "es.json nav.radios: not a string"),
				       ({"radio.description": "Una radio"}, "es.json radio.description: placeholders")):
			with self.subTest(problem=problem), self.assertRaises(repo.SourceError) as e:
				site(True, extra)
			self.assertIn(problem, str(e.exception))
		# without --strict, a catalog the site can be built with only warns
		warnings = site(False, {"radio.description": "Una radio"}).warnings
		self.assertEqual(len(warnings), 1)
		self.assertIn("placeholders", warnings[0])

	def test_strict_build_command(self):
		spec = importlib.util.spec_from_file_location("site_build", repo.path("site", "build.py"))
		command = importlib.util.module_from_spec(spec)
		spec.loader.exec_module(command)
		with tempfile.TemporaryDirectory() as tmp, mock.patch.object(i18n, "check", return_value=["es.json: not an object"]), \
				contextlib.redirect_stderr(io.StringIO()) as err:
			self.assertEqual(command.main(["--strict", "--out", os.path.join(tmp, "site")]), 1)
			self.assertEqual(os.listdir(tmp), [])	# stopped before it wrote anything
		self.assertIn("es.json: not an object", err.getvalue())


class Plurals(unittest.TestCase):
	def setUp(self):
		self.tmp = tempfile.mkdtemp()
		catalogs(self.tmp, {"screens.count.one": "una captura · {display}", "screens.count.other": "{n} capturas · {display}"},
			 languages=[{"code": "en", "name": "English"}, {"code": "es", "name": "Español"}, {"code": "fr", "name": "Français"}])
		shutil.copy(os.path.join(self.tmp, "en.json"), os.path.join(self.tmp, "fr.json"))
		self.c = i18n.load(self.tmp)

	def tearDown(self):
		shutil.rmtree(self.tmp)

	def test_forms(self):
		self.assertEqual(self.c.t("en", "screens.count", n=1, display="d"), "1 screen · d")
		self.assertEqual(self.c.t("en", "screens.count", n=0, display="d"), "0 screens · d")
		self.assertEqual(self.c.t("es", "screens.count", n=1, display="d"), "una captura · d")
		self.assertEqual(self.c.t("es", "screens.count", n=4, display="d"), "4 capturas · d")
		self.assertEqual(i18n.plural("fr", 0), "one")
		self.assertEqual(i18n.plural("pt-BR", 1), "one")
		self.assertEqual(i18n.plural("ru", 22), "few")

	def test_scripts_get_the_language_forms_only(self):
		es = self.c.subset("es", ("screens.",))
		self.assertEqual(es["screens.count.other"], "{n} capturas · {display}")
		self.assertEqual(es["screens.count.one"], "una captura · {display}")
		self.assertEqual(self.c.subset("en", ("screens.",))["screens.count.one"], "{n} screen · {display}")


class SecondLanguage(unittest.TestCase):
	"""A whole build with a made-up Spanish catalog: pages under /es/, the switcher, the alternate links, and English
	for every key the catalog lacks."""

	@classmethod
	def setUpClass(cls):
		cls.tmp = tempfile.mkdtemp()
		cls.out = os.path.join(cls.tmp, "site")
		os.makedirs(os.path.join(cls.tmp, "i18n"))
		cats = catalogs(os.path.join(cls.tmp, "i18n"),
				{"nav.radios": "Radios (es)", "home.title": "Inicio", "flash.title": "Instalar (es)",
				 "screens.count.one": "una captura · {display}", "screens.count.other": "{n} capturas · {display}"})
		site = build.Site(cls.out, "https://github.com/o/r", "main", log=lambda *a: None, i18n_dir=cats)
		cls.warnings = site.build()

	@classmethod
	def tearDownClass(cls):
		shutil.rmtree(cls.tmp)

	def read(self, rel):
		with open(os.path.join(self.out, rel), encoding="utf-8") as f:
			return f.read()

	def test_builds_clean(self):
		# the build's other checks (a feature without a feature-matrix row) are the main build's, not this test's
		self.assertEqual([w for w in self.warnings if "feature-matrix" not in w], [])

	def test_pages_under_the_code(self):
		for rel in ("index.html", "radios/index.html", "flash/index.html", "codeplug/index.html", "tools/index.html",
			    "features/index.html", "screenshots/index.html", "docs/index.html", "404.html"):
			page = self.read("es/" + rel)
			self.assertIn('<html lang="es" dir="ltr">', page, rel)
		self.assertIn('<html lang="en" dir="ltr">', self.read("index.html"))

	def test_switcher_and_alternates(self):
		page = self.read("es/radios/index.html")
		sw = re.search(r'<details class="lang-switch">(.*?)</details>', page).group(1)
		self.assertIn('>ES</summary>', sw)	# the menu shows the page's language
		self.assertRegex(sw, r'href="\.\./\.\./radios/index\.html" lang="en" hreflang="en" data-hint="[^"]+" data-go="[^"]+" '
				 r'data-no="[^"]+">English</a>')
		self.assertRegex(sw, r'href="\.\./\.\./es/radios/index\.html" aria-current="true" lang="es" hreflang="es" '
				 r'data-hint="[^"]+"[^>]*>Español</a>')
		self.assertIn('<link rel="alternate" hreflang="en" href="https://radiofoundry.org/radios/">', page)
		self.assertIn('<link rel="alternate" hreflang="es" href="https://radiofoundry.org/es/radios/">', page)
		self.assertIn('<link rel="alternate" hreflang="x-default" href="https://radiofoundry.org/radios/">', page)
		self.assertIn('<meta property="og:locale" content="es_ES">', page)
		self.assertIn('lang-switch', self.read("radios/index.html"))

	def test_translated_and_fallback(self):
		page = self.read("es/index.html")
		self.assertIn("<title>Inicio · RadioFoundry</title>", page)
		self.assertIn(">Radios (es)</a>", page)
		self.assertIn(">Features</a>", page)	# not in the catalog: English
		# links between pages stay in the language
		self.assertIn('href="../es/features/index.html"', page)
		self.assertIn("capturas · ", self.read("es/screenshots/index.html"))

	def test_scripts_get_the_language(self):
		strings = json.loads(re.search(r'<script type="application/json" id="i18n">(.*?)</script>',
					       self.read("es/flash/index.html"), re.S).group(1).replace("<\\/", "</"))
		self.assertEqual(strings["flash.title"], "Instalar (es)")
		self.assertIn("flash.build.pack_text", strings)	# English fills in

	def test_privacy_page(self):
		# both forms, in each language, with their script and its strings; the flash page's notice and the Support
		# page link to it, and no email address is left in the notice
		for prefix in ("", "es/"):
			page = self.read(prefix + "support/privacy.html")
			for el in ('<form id="privacy-erase"', 'id="privacy-saved-list"', 'id="privacy-ids"', 'id="privacy-my-ip"',
				   '<form id="privacy-ask"', '<option value="copy">', '<option value="object">', '<option value="other">',
				   'id="privacy-message"', 'type="email" id="privacy-email"', 'static/js/privacy.js'):
				self.assertIn(el, page, prefix)
			strings = json.loads(re.search(r'<script type="application/json" id="i18n">(.*?)</script>', page, re.S)
					     .group(1).replace("<\\/", "</"))
			self.assertIn("privacy.count.flashes.other", strings)
			self.assertIn("flash.task.install", strings)
			flash = self.read(prefix + "flash/index.html")
			link = 'href="%ssupport/privacy.html"' % ("../../es/" if prefix else "../")
			self.assertIn(link, flash)
			self.assertIn('<details class="wrap flash-log small" id="privacy">', flash)
			self.assertNotIn("mailto:", flash)
			self.assertNotIn("privacy-mail", flash)
			self.assertIn(link, self.read(prefix + "support/index.html"))
		self.assertIn('<html lang="es" dir="ltr">', self.read("es/support/privacy.html"))

	def test_codeplug_page_has_its_scripts_keys(self):
		# the page gets the keys under a few prefixes only: one outside them shows as the key itself (flash.net.*)
		strings = json.loads(re.search(r'<script type="application/json" id="i18n">(.*?)</script>',
					       self.read("codeplug/index.html"), re.S).group(1).replace("<\\/", "</"))
		with open(EN, encoding="utf-8") as f:
			known = set(json.load(f))
		js = repo.path("site", "static", "js", "editor")
		for name in sorted(os.listdir(js)):
			with open(os.path.join(js, name), encoding="utf-8") as f:
				used = set(re.findall(r'"([a-z_]+(?:\.[a-z0-9_]+)+)"', f.read())) & known
			self.assertEqual(sorted(used - set(strings)), [], name)

	def test_every_page_has_the_keys_its_modules_ask_for(self):
		# A page's script gets the keys under a few prefixes only (build.py). A key a module asks for outside them shows
		# as the key itself: flash.stay_on_page in the editor (#938). The modules are followed through their imports,
		# since flasher/dom.js and link.js serve several pages. Only keys written out in a call to t(), tOr() or opt()
		# are seen; a key built from a variable is not.
		with open(EN, encoding="utf-8") as f:
			known = set(json.load(f))
		root = repo.path("site", "static", "js")
		call = re.compile(r'\b(?:t|tOr|opt)\(\s*"([a-z][a-z0-9_.]+)"')
		built = re.compile(r'\b(?:t|tOr|opt)\(\s*`([a-z][a-z0-9_.]*)\$\{')
		link = re.compile(r'(?:import|export)\s[^;]*?from\s+"(\.[^"]+)"|import\s+"(\.[^"]+)"')

		def modules(path, seen):
			if path in seen or not os.path.exists(path):
				return seen
			seen.add(path)
			with open(path, encoding="utf-8") as f:
				for a, b in link.findall(f.read()):
					modules(os.path.normpath(os.path.join(os.path.dirname(path), a or b)), seen)
			return seen

		checked = 0
		for dirpath, dirs, files in os.walk(self.out):
			if dirpath == self.out:
				dirs[:] = [d for d in dirs if d != "es" and d != "static"]
			for name in files:
				if not name.endswith(".html"):
					continue
				with open(os.path.join(dirpath, name), encoding="utf-8") as f:
					html = f.read()
				data = re.search(r'<script type="application/json" id="i18n">(.*?)</script>', html, re.S)
				# the page's own scripts: site.js is on every page and has no catalog of its own
				entries = [e for e in re.findall(r'<script type="module" src="[^"]*static/js/([^"?]+\.js)', html) if e != "site.js"]
				if not data or not entries:
					continue
				page = os.path.relpath(os.path.join(dirpath, name), self.out)
				strings = json.loads(data.group(1).replace("<\\/", "</"))
				asked, prefixes = {}, {}
				graph = set()
				for entry in entries:
					modules(os.path.join(root, entry), graph)
				for path in graph:
					with open(path, encoding="utf-8") as f:
						src = f.read()
					for key in call.findall(src):
						if key in known:
							asked.setdefault(key, set()).add(os.path.basename(path))
					for key in built.findall(src):
						prefixes.setdefault(key, set()).add(os.path.basename(path))
				self.assertEqual({k: sorted(v) for k, v in asked.items() if k not in strings}, {}, page)
				self.assertEqual({k: sorted(v) for k, v in prefixes.items()
						  if any(x.startswith(k) for x in known) and not any(x.startswith(k) for x in strings)}, {}, page)
				checked += 1
		self.assertGreaterEqual(checked, 4, "the codeplug, flash, tools and satellite pages at least")

	def test_english_docs_marked(self):
		page = self.read("es/docs/user/02-installing.html")
		self.assertIn('<p class="notice">', page)
		self.assertIn('<div lang="en">', page)


if __name__ == "__main__":
	unittest.main()
