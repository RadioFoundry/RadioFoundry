# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Command-line entry point for RigBridge."""

from __future__ import annotations

import argparse
import asyncio
import getpass
import logging
import os
import sys
from pathlib import Path

from . import __version__
from .config import Config, load_config
from .service import RigBridge


def parser() -> argparse.ArgumentParser:
	ap = argparse.ArgumentParser(
		prog="rigbridge",
		description="Serve RadioFoundry web control and browser microphone audio through a radio USB network link.",
	)
	ap.add_argument("--config", help="TOML configuration file")
	ap.add_argument("--radio", dest="radio_host", help="radio IPv4/IPv6 address")
	ap.add_argument("--radio-http-port", type=int, help="radio HTTP and WebSocket port (default 80)")
	ap.add_argument("--radio-ws-path", help="radio control WebSocket path (default /ws)")
	ap.add_argument("--usrp-port", type=int, help="radio USRP UDP port (default 34001)")
	ap.add_argument("--udp-bind-ip", help="local UDP bind address for the radio link")
	ap.add_argument("--udp-bind-port", type=int, help="local UDP audio port (default 32001)")
	ap.add_argument("--web-bind-ip", help="browser service bind address (default 127.0.0.1)")
	ap.add_argument("--web-port", type=int, help="browser service port (default 8765)")
	ap.add_argument("--tls", dest="tls_mode", choices=("off", "direct", "proxy"), help="TLS termination mode")
	ap.add_argument("--tls-cert", help="certificate file for direct TLS")
	ap.add_argument("--tls-key", help="private key file for direct TLS")
	ap.add_argument("--auth", dest="auth_mode", choices=("off", "local", "proxy"), help="authentication mode")
	ap.add_argument("--auth-username", help="username for local authentication")
	ap.add_argument("--trusted-proxy", action="append", dest="trusted_proxy_ips",
				 help="trusted reverse-proxy IP address; repeat as needed")
	ap.add_argument("--rigctld-target", dest="rigctld_target_host", help="optional rigctld target host")
	ap.add_argument("--rigctld-target-port", type=int, help="optional rigctld target port (default 4532)")
	ap.add_argument("--rigctld-bind-ip", help="local rigctld relay bind address")
	ap.add_argument("--rigctld-bind-port", type=int, help="local rigctld relay port")
	ap.add_argument("--check-config", action="store_true", help="validate configuration and exit")
	ap.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
	return ap


def build_config(args: argparse.Namespace) -> Config:
	overrides = {key: getattr(args, key) for key in (
		"radio_host", "radio_http_port", "radio_ws_path", "usrp_port", "udp_bind_ip", "udp_bind_port",
		"web_bind_ip", "web_port", "tls_mode", "tls_cert", "tls_key", "auth_mode", "auth_username",
		"trusted_proxy_ips", "rigctld_target_host", "rigctld_target_port", "rigctld_bind_ip", "rigctld_bind_port",
	)}
	return load_config(args.config, overrides)


async def run(config: Config, password: str | None) -> None:
	bridge = RigBridge(config, password)
	try:
		await bridge.start()
		await asyncio.Future()
	finally:
		await bridge.close()


def main() -> int:
	args = parser().parse_args()
	try:
		config = build_config(args)
	except (OSError, ValueError, TypeError) as exc:
		print(f"rigbridge: invalid configuration: {exc}", file=sys.stderr)
		return 2
	if args.check_config:
		print(f"Configuration valid: radio {config.radio_host}:{config.radio_http_port}, "
			  f"web {config.web_bind_ip}:{config.web_port}, UDP {config.udp_bind_ip}:{config.udp_bind_port}")
		return 0
	password = None
	if config.auth_mode == "local":
		password = os.environ.get("RIGBRIDGE_PASSWORD")
		credential_dir = os.environ.get("CREDENTIALS_DIRECTORY")
		if password is None and credential_dir:
			try:
				password = (Path(credential_dir) / "rigbridge-password").read_text(encoding="utf-8").rstrip("\r\n")
			except OSError:
				password = None
		if password is None and sys.stdin.isatty():
			password = getpass.getpass("RigBridge password: ")
		if not password:
			print("rigbridge: set RIGBRIDGE_PASSWORD or start from an interactive terminal for local authentication",
				  file=sys.stderr)
			return 2
	logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
	try:
		asyncio.run(run(config, password))
	except KeyboardInterrupt:
		return 0
	except (OSError, ValueError) as exc:
		logging.getLogger("rigbridge").error("startup failed: %s", exc)
		return 1
	return 0


if __name__ == "__main__":
	sys.exit(main())
