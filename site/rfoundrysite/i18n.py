# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""String catalogs: site/i18n/<lang>.json, flat "key": "text" maps, and site/i18n/languages.json. The default
language's catalog must have every key the templates and scripts use; another language falls back to it key by key
(docs/dev/website.md "Translating").

A count gets plural forms: key.one, key.other (and key.few, key.many, ... where the language has them), picked by the
number passed as n (plural()). English needs only one and other.

Texts that come from the repository (feature help, variant reasons, radio facts) are English at the source. A
catalog can override them by key (feature.<SWITCH>.title, feature.<SWITCH>.help, variant.<id>.title,
variant.<id>.summary) without touching the source.
"""
import json
import os
import re

from . import repo

# CLDR plural categories of whole numbers, by language: what isn't listed uses English's (one for 1, else other).
# Add a language here when its rule differs; the scripts use the browser's Intl.PluralRules instead.
PLURAL_RULES = {
	"fr": lambda n: "one" if n in (0, 1) else "other",
	"pt": lambda n: "one" if n in (0, 1) else "other",
	"es": lambda n: "one" if n == 1 else "many" if n and n % 1000000 == 0 else "other",
	"ja": lambda n: "other", "ko": lambda n: "other", "zh": lambda n: "other", "vi": lambda n: "other",
	"pl": lambda n: "one" if n == 1 else "few" if n % 10 in (2, 3, 4) and n % 100 not in (12, 13, 14) else "many",
	"ru": lambda n: ("one" if n % 10 == 1 and n % 100 != 11 else "few" if n % 10 in (2, 3, 4) and n % 100 not in (12, 13, 14)
			 else "many"),
	"uk": lambda n: ("one" if n % 10 == 1 and n % 100 != 11 else "few" if n % 10 in (2, 3, 4) and n % 100 not in (12, 13, 14)
			 else "many"),
}
PLURAL_CATEGORIES = ("zero", "one", "two", "few", "many", "other")


def plural(lang, n):
	"""The plural category of the whole number n in a language."""
	return PLURAL_RULES.get(lang.split("-")[0], lambda n: "one" if n == 1 else "other")(n)


def plural_base(key):
	"""The key of a plural family (x.one -> x), or None for a plain key."""
	base, _, cat = key.rpartition(".")
	return base if base and cat in PLURAL_CATEGORIES else None


class Catalogs:
	def __init__(self, directory):
		with open(os.path.join(directory, "languages.json"), encoding="utf-8") as f:
			meta = json.load(f)
		self.default = meta["default"]
		self.languages = meta["languages"]		# [{code, name, dir}]
		self.codes = [l["code"] for l in self.languages]
		self.cat = {}
		for code in self.codes:
			with open(os.path.join(directory, code + ".json"), encoding="utf-8") as f:
				self.cat[code] = {k: v for k, v in json.load(f).items() if not k.startswith("_")}
			# A language's own translation of text that comes from the repository (feature titles and descriptions,
			# group names, variant summaries; docs/dev/website.md "Translating"). The default catalog doesn't carry
			# those keys, so another language falls back to the source and owes nothing: a translation may add them on
			# its own, in <code>.overrides.json, and it is never a key the catalogs' completeness check asks for.
			over = os.path.join(directory, code + ".overrides.json")
			if os.path.isfile(over):
				with open(over, encoding="utf-8") as f:
					self.cat[code].update({k: v for k, v in json.load(f).items() if not k.startswith("_")})
		self.missing = set()

	def t(self, lang, key, **fmt):
		text = self.cat.get(lang, {}).get(key)
		if text is None:
			text = self.cat[self.default].get(key)
		if text is None:
			text = self.plural_text(lang, key, fmt.get("n"))
		if text is None:
			self.missing.add(key)
			text = key
		return text.format(**fmt) if fmt else text

	def plural_text(self, lang, key, n):
		"""A plural family's form for n: the language's own forms when it has the family, else the default's."""
		for code in (lang, self.default):
			cat = self.cat.get(code, {})
			if key + ".other" in cat:
				form = cat.get("%s.%s" % (key, plural(code, n))) if isinstance(n, int) else None
				return form or cat[key + ".other"]
		return None

	def has(self, lang, key):
		return key in self.cat.get(lang, {}) or key in self.cat[self.default]

	def opt(self, lang, key, fallback):
		"""A catalog override of a text that comes from the repository, else the repository text."""
		return self.cat.get(lang, {}).get(key) or self.cat[self.default].get(key) or fallback

	def prefix(self, lang):
		"""URL prefix of a language: the default lives at the root."""
		return "" if lang == self.default else lang + "/"

	def subset(self, lang, prefixes):
		"""The keys under the given prefixes, for scripts (the default language filled in)."""
		out = {}
		own = self.cat.get(lang, {})
		for src in (self.cat[self.default], own):
			for k, v in src.items():
				if not any(k.startswith(p) for p in prefixes):
					continue
				# a plural family the language has: its own forms only (another language has other categories)
				base = plural_base(k)
				if src is not own and base and base + ".other" in own:
					continue
				out[k] = v
		return out

	def unused_check(self):
		return sorted(self.missing)


def load(directory=None):
	return Catalogs(directory or repo.path("site", "i18n"))


PLACEHOLDER = re.compile(r"\{\{.*?\}\}|\{\w+\}")
# the HTML a string may carry; anything else in angle brackets is text ("<radio address>")
TAG = re.compile(r"</?(?:a|abbr|b|br|code|em|i|kbd|small|span|strong)\b[^<>]*>")


def _pairs(pairs):
	data, duplicates = {}, set()
	for key, value in pairs:
		if key in data:
			duplicates.add(key)
		data[key] = value
	if duplicates:
		raise ValueError("duplicate keys: %s" % ", ".join(sorted(duplicates)))
	return data


def _languages(meta, errors):
	"""Return each usable code once, in file order. No comparison is possible without a valid default."""
	where = "site/i18n/languages.json"
	default, languages = meta.get("default"), meta.get("languages")
	if not isinstance(default, str) or not default:
		errors.append("%s: expected a nonempty default language code" % where)
		return []
	if not isinstance(languages, list):
		errors.append("%s: languages must be an array including the default language" % where)
		return []
	first, repeated = {}, set()
	for i, entry in enumerate(languages):
		if not isinstance(entry, dict):
			errors.append("%s: languages[%d] must be an object" % (where, i))
			continue
		code, name = entry.get("code"), entry.get("name")
		if (not isinstance(code, str) or not re.fullmatch(r"[a-z]{2,3}(-[A-Za-z0-9]+)*", code)
				or not isinstance(name, str) or not name or entry.get("dir", "ltr") not in ("ltr", "rtl")):
			errors.append('%s: languages[%d] needs a code ("es", "pt-BR"), a name and dir ltr or rtl' % (where, i))
			continue
		if not isinstance(entry.get("locale", ""), str):
			errors.append("%s: languages[%d] locale: not a string" % (where, i))
		if code not in first:
			first[code] = i
		elif code not in repeated:
			errors.append("%s: duplicate language code %s at languages[%d] and languages[%d]" % (where, code, first[code], i))
			repeated.add(code)
	if default not in first:
		if first or not languages:	# if every entry was malformed, report those errors first
			errors.append("%s: the default %r needs a valid language entry" % (where, default))
		return []
	return list(first)


def _catalogs(directory, errors):
	"""Read the default and each usable translation. Only check() reports load errors."""
	directory = directory or repo.path("site", "i18n")

	def read(name):
		try:
			with open(os.path.join(directory, name), encoding="utf-8") as f:
				data = json.load(f, object_pairs_hook=_pairs)
		except (OSError, ValueError) as e:
			errors.append("site/i18n/%s: %s" % (name, e))
			return None
		if not isinstance(data, dict):
			errors.append("site/i18n/%s: not an object" % name)
			return None
		return data

	meta = read("languages.json")
	if meta is None:
		return
	codes = _languages(meta, errors)
	if not codes:
		return
	default = meta["default"]
	base = read(default + ".json")
	if base is None:
		return
	sources = [(default + ".json", base)]
	for code in codes:
		name = code + ".overrides.json"
		if os.path.isfile(os.path.join(directory, name)):
			sources.append((name, read(name) or {}))	# its keys aren't in the default catalog
	for name, texts in sources:
		for key, text in texts.items():
			if not key.startswith("_") and not isinstance(text, str):
				errors.append("site/i18n/%s %s: not a string" % (name, key))

	def translations():
		for code in codes:
			if code != default:
				cat = read(code + ".json")
				if cat is not None:
					yield code, cat

	return default, base, translations()


def check(directory=None):
	"""What is wrong with the catalogs (docs/dev/website.md "Translating"), as messages; [] when nothing. Every file is
	a JSON object without duplicate keys. Language codes are unique and catalog texts are strings. A language other than
	the default has only keys the default has (a plural form also where the default has that family: key.other), each
	a string with the default's placeholders ({name}, {{...}}) and HTML tags. A plural form other than "other" may leave
	{n} out ("one file"). <code>.overrides.json, when there is one, is an object with string texts too."""
	out = []
	loaded = _catalogs(directory, out)
	if loaded is None:
		return out
	default, base, translations = loaded
	for code, cat in translations:
		for key, text in cat.items():
			if key.startswith("_"):
				continue
			where = "site/i18n/%s.json %s" % (code, key)
			fam = plural_base(key)
			if key in base:
				src = base[key]
			elif fam and fam + ".other" in base:
				src = base[fam + ".other"]
			else:
				out.append("%s: not in %s.json" % (where, default) + (" (add the plural forms there first)" if fam else ""))
				continue
			if not isinstance(text, str):
				out.append("%s: not a string" % where)
				continue
			if not isinstance(src, str):
				continue	# reported in the default catalog
			want, got = set(PLACEHOLDER.findall(src)), set(PLACEHOLDER.findall(text))
			if fam and fam + ".other" in base and not key.endswith(".other") and "{n}" in want:
				got.add("{n}")	# "one file": a form for one count may leave the number out
			if want != got:
				out.append("%s: placeholders %s, the %s text has %s" % (where, " ".join(sorted(got)) or "none", default,
										" ".join(sorted(want)) or "none"))
			if sorted(TAG.findall(src)) != sorted(TAG.findall(text)):
				out.append("%s: HTML tags differ from the %s text" % (where, default))
	return out


def missing(directory=None):
	"""The keys a language other than the default lacks, as messages (one a language). The site shows the default's
	text for them, so the build passes; a pull request leaves none (docs/dev/translating.md). A plural family needs
	only its .other form."""
	loaded = _catalogs(directory, [])
	if loaded is None:
		return []	# check() reports it
	_, base, translations = loaded
	required = set()
	for key, text in base.items():
		if key.startswith("_") or not isinstance(text, str):
			continue
		family = plural_base(key)
		if family and family + ".other" in base:
			key = family + ".other"
			if not isinstance(base[key], str):
				continue	# a valid .one must not make a malformed .other a translation requirement
		required.add(key)
	want = sorted(required)
	out = []
	for code, cat in translations:
		lack = [k for k in want if k not in cat]
		if lack:
			out.append("site/i18n/%s.json: %d key(s) not translated: %s%s" % (code, len(lack), ", ".join(lack[:10]),
											   " ..." if len(lack) > 10 else ""))
	return out


if __name__ == "__main__":
	import sys
	problems = check(sys.argv[1] if len(sys.argv) > 1 else None)
	problems += missing(sys.argv[1] if len(sys.argv) > 1 else None)
	for p in problems:
		print(p)
	print("i18n: %s" % ("%d problem(s)" % len(problems) if problems else "catalogs ok"))
	sys.exit(1 if problems else 0)
