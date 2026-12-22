#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Post a Discord webhook notification when new builds are published to main."""

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request

FLASH_URL = "https://radiofoundry.org/flash"
FLASH_LABEL = "RadioFoundry.org/flash"
EMBED_COLOR = 0x2B8A3E
USER_AGENT = "RadioFoundry-Release-Notify/1.0"
MAX_PRS_SHOWN = 10

_SQUASH_PR_RE = re.compile(r"^(.*?)\s*\(#(\d+)\)\s*$")
_MERGE_PR_RE = re.compile(r"^Merge pull request #(\d+)\b")


def _truncate(text, limit=120):
	text = text.strip()
	if len(text) <= limit:
		return text
	return text[: limit - 3].rstrip() + "..."


def _extract_pr(message):
	"""Return (pr_number, title) if message represents a merged PR, else None."""
	lines = [line.strip() for line in (message or "").splitlines()]
	first = lines[0] if lines else ""
	if not first:
		return None

	m = _SQUASH_PR_RE.match(first)
	if m:
		title = m.group(1).strip() or f"Pull request #{m.group(2)}"
		return m.group(2), _truncate(title)

	m = _MERGE_PR_RE.match(first)
	if m:
		body_title = next((line for line in lines[1:] if line), "")
		title = body_title or f"Pull request #{m.group(1)}"
		return m.group(1), _truncate(title)

	return None


def _repo_url_from_event(event):
	repo_url = (event.get("repository") or {}).get("html_url")
	if repo_url:
		return repo_url.rstrip("/")
	server = os.environ.get("GITHUB_SERVER_URL", "").rstrip("/")
	repo = os.environ.get("GITHUB_REPOSITORY", "").strip("/")
	if server and repo:
		return f"{server}/{repo}"
	return ""


def build_payload(event, event_name="push", sha_fallback="", actor_fallback=""):
	"""Build a Discord webhook JSON payload from a GitHub Actions event dict.

	Returns None when the event should not produce a notification (for example,
	a deleted branch ref).
	"""
	if event_name == "push" and event.get("deleted"):
		return None

	commits = event.get("commits") or []
	head_commit = event.get("head_commit") or (commits[-1] if commits else {})

	if event_name == "push":
		commit_count = len(commits)
		if commit_count == 0:
			if not head_commit:
				return None
			commit_count = 1
	else:
		commit_count = len(commits) or 1

	sha = head_commit.get("id") or sha_fallback
	short_sha = sha[:8] if sha else ""
	flash_url = f"{FLASH_URL}?version={sha}" if sha else FLASH_URL
	repo_url = _repo_url_from_event(event)
	compare_url = event.get("compare") or ""
	compare_commits_url = f"{compare_url}#commits_bucket" if compare_url else ""
	timestamp = head_commit.get("timestamp")

	prs = []
	seen_prs = set()
	other_count = 0
	for c in commits:
		pr = _extract_pr(c.get("message", ""))
		if pr:
			pr_num, pr_title = pr
			if pr_num not in seen_prs:
				seen_prs.add(pr_num)
				prs.append((pr_num, pr_title))
		else:
			other_count += 1

	if not commits and head_commit:
		pr = _extract_pr(head_commit.get("message", ""))
		if pr:
			prs.append(pr)
		else:
			other_count = 1

	desc_lines = [
		f"A new firmware release is available now at **[{FLASH_LABEL}]({flash_url})**."
	]

	what_changed_lines = []
	for pr_num, pr_title in prs[:MAX_PRS_SHOWN]:
		if repo_url:
			what_changed_lines.append(f"- {pr_title} ([#{pr_num}]({repo_url}/pull/{pr_num}))")
		else:
			what_changed_lines.append(f"- {pr_title} (#{pr_num})")

	extra_prs = len(prs) - MAX_PRS_SHOWN
	if extra_prs > 0:
		pr_word = "pull request" if extra_prs == 1 else "pull requests"
		what_changed_lines.append(f"- …and {extra_prs} more {pr_word}")

	if other_count > 0:
		if what_changed_lines:
			other_word = "other change" if other_count == 1 else "other changes"
			what_changed_lines.append(f"- {other_count} {other_word}")
		else:
			change_word = "change" if other_count == 1 else "changes"
			what_changed_lines.append(f"- {other_count} {change_word}")

	bottom_parts = []
	if short_sha:
		bottom_parts.append(f"Build `{short_sha}`")
	if compare_commits_url:
		bottom_parts.append(f"[View change list]({compare_commits_url})")

	fields = []
	if what_changed_lines:
		value = "\n".join(what_changed_lines)
		if bottom_parts:
			value += "\n\n" + " • ".join(bottom_parts)
		fields.append(
			{
				"name": "What's New",
				"value": value,
				"inline": False,
			}
		)
	elif bottom_parts:
		desc_lines.append(" • ".join(bottom_parts))

	embed = {
		"title": "New Firmware Release Available",
		"url": flash_url,
		"description": "\n".join(desc_lines),
		"color": EMBED_COLOR,
	}
	if fields:
		embed["fields"] = fields
	embed["footer"] = {"text": "RadioFoundry"}
	if timestamp:
		embed["timestamp"] = timestamp

	return {
		"username": "RadioFoundry Releases",
		"embeds": [embed],
	}


def post_webhook(webhook_url, payload, timeout=30):
	"""Send a JSON payload to a Discord webhook URL."""
	data = json.dumps(payload).encode("utf-8")
	req = urllib.request.Request(
		webhook_url,
		data=data,
		headers={
			"Content-Type": "application/json",
			"User-Agent": USER_AGENT,
		},
		method="POST",
	)
	try:
		with urllib.request.urlopen(req, timeout=timeout) as resp:
			if resp.status not in (200, 204):
				raise RuntimeError(f"Unexpected Discord response status: {resp.status}")
	except urllib.error.HTTPError as exc:
		body = exc.read().decode("utf-8", errors="replace")
		raise RuntimeError(f"Discord webhook failed ({exc.code}): {body}") from exc


def _self_test():
	single_push = {
		"ref": "refs/heads/main",
		"repository": {"html_url": "https://github.com/RadioFoundry/RadioFoundry"},
		"compare": "https://github.com/RadioFoundry/RadioFoundry/compare/abc1234...def5678",
		"commits": [
			{
				"id": "def5678901234567890",
				"message": "core: fix DMR slot timing (#1442)\n\nDetailed body.",
				"timestamp": "2026-12-05T12:00:00Z",
			}
		],
	}
	p1 = build_payload(single_push, event_name="push")
	assert p1 is not None
	e1 = p1["embeds"][0]
	expected_url = f"{FLASH_URL}?version=def5678901234567890"
	assert e1["url"] == expected_url
	assert f"[{FLASH_LABEL}]({expected_url})" in e1["description"]
	assert len(e1["fields"]) == 1
	assert e1["fields"][0]["name"] == "What's New"
	assert "core: fix DMR slot timing ([#1442](https://github.com/RadioFoundry/RadioFoundry/pull/1442))" in e1["fields"][0]["value"]
	assert "Build `def56789`" in e1["fields"][0]["value"]
	assert "#commits_bucket" in e1["fields"][0]["value"]
	assert e1["footer"]["text"] == "RadioFoundry"

	multi_push = {
		"ref": "refs/heads/main",
		"repository": {"html_url": "https://github.com/RadioFoundry/RadioFoundry"},
		"commits": [
			{"id": "11111111", "message": "docs: update readme"},
			{"id": "22222222", "message": "Quick Menu: Power: always three levels (#1443)"},
			{"id": "33333333", "message": "Merge pull request #42 from RadioFoundry/fix\n\nFix audio gain"},
		],
		"head_commit": {
			"id": "33333333abcdef",
			"message": "Merge pull request #42 from RadioFoundry/fix\n\nFix audio gain",
		},
	}
	p2 = build_payload(multi_push, event_name="push")
	assert p2 is not None
	e2 = p2["embeds"][0]
	assert e2["fields"][0]["name"] == "What's New"
	whats_new = e2["fields"][0]["value"]
	assert "Quick Menu: Power: always three levels ([#1443]" in whats_new
	assert "Fix audio gain ([#42]" in whats_new
	assert "- 1 other change\n" in whats_new
	assert "- + " not in whats_new
	assert "Build `33333333`" in whats_new

	no_pr_push = {
		"ref": "refs/heads/main",
		"repository": {"html_url": "https://github.com/RadioFoundry/RadioFoundry"},
		"commits": [
			{"id": "11111111", "message": "docs: update readme"},
			{"id": "22222222", "message": "tools: lint fix"},
			{"id": "33333333", "message": "core: tighten bounds"},
		],
	}
	p3 = build_payload(no_pr_push, event_name="push")
	assert p3 is not None
	assert p3["embeds"][0]["fields"][0]["value"].startswith("- 3 changes\n")

	deleted_push = {"ref": "refs/heads/main", "deleted": True, "commits": []}
	assert build_payload(deleted_push, event_name="push") is None

	dispatch = build_payload({}, event_name="workflow_dispatch", sha_fallback="deadbeef1234")
	assert dispatch is not None
	assert "Build `deadbeef`" in dispatch["embeds"][0]["description"]
	print("discord_release_notify: self-test passed")


def main():
	parser = argparse.ArgumentParser(description="Notify Discord on pushes to main.")
	parser.add_argument("--event", default=os.environ.get("GITHUB_EVENT_PATH", ""), help="Path to GitHub event JSON")
	parser.add_argument(
		"--webhook",
		default=os.environ.get("DISCORD_FIRMWARE_RELEASES_WEBHOOK_URL", ""),
		help="Discord #firmware-releases webhook URL",
	)
	parser.add_argument("--dry-run", action="store_true", help="Print payload without sending")
	parser.add_argument("--self-test", action="store_true", help="Run built-in self-tests")
	args = parser.parse_args()

	if args.self_test:
		_self_test()
		return 0

	if not args.event or not os.path.isfile(args.event):
		print(f"error: event file not found: {args.event!r}", file=sys.stderr)
		return 1

	with open(args.event, encoding="utf-8") as f:
		event = json.load(f)

	payload = build_payload(
		event,
		event_name=os.environ.get("GITHUB_EVENT_NAME", "push"),
		sha_fallback=os.environ.get("GITHUB_SHA", ""),
		actor_fallback=os.environ.get("GITHUB_ACTOR", ""),
	)
	if payload is None:
		print("No changes to report; skipping Discord notification.")
		return 0

	if args.dry_run:
		print(json.dumps(payload, indent=2))
		return 0

	if not args.webhook:
		print("::notice::DISCORD_FIRMWARE_RELEASES_WEBHOOK_URL is not configured; skipping Discord notification.")
		return 0

	post_webhook(args.webhook, payload)
	print("Discord release notification sent.")
	return 0


if __name__ == "__main__":
	sys.exit(main())
