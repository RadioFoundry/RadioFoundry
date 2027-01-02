# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Configuration loading and validation for RigBridge."""

from __future__ import annotations

from dataclasses import dataclass, fields
import ipaddress
from pathlib import Path
import re
import ssl
import tomllib


@dataclass(frozen=True)
class Config:
	radio_host: str | None = None
	radio_http_port: int = 80
	radio_ws_path: str = "/ws"
	usrp_port: int = 34001
	udp_bind_ip: str = "0.0.0.0"
	udp_bind_port: int = 32001
	web_bind_ip: str = "127.0.0.1"
	web_port: int = 8765
	tls_mode: str = "off"
	tls_cert: str | None = None
	tls_key: str | None = None
	auth_mode: str = "off"
	auth_username: str = "radio"
	trusted_proxy_ips: tuple[str, ...] = ()
	rigctld_target_host: str | None = None
	rigctld_target_port: int = 4532
	rigctld_bind_ip: str = "127.0.0.1"
	rigctld_bind_port: int = 4532


_PORTS = ("radio_http_port", "usrp_port", "udp_bind_port", "web_port", "rigctld_target_port", "rigctld_bind_port")
_HOSTNAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9.-]{0,252}$")


def load_config(path: str | None, overrides: dict[str, object] | None = None) -> Config:
	values: dict[str, object] = {}
	if path:
		with open(path, "rb") as f:
			data = tomllib.load(f)
		if set(data) == {"rigbridge"} and isinstance(data["rigbridge"], dict):
			data = data["rigbridge"]
		allowed = {f.name for f in fields(Config)}
		unknown = sorted(set(data) - allowed)
		if unknown:
			raise ValueError(f"unknown configuration setting(s): {', '.join(unknown)}")
		values.update(data)
	if overrides:
		values.update({k: v for k, v in overrides.items() if v is not None})
	if "trusted_proxy_ips" in values:
		values["trusted_proxy_ips"] = tuple(values["trusted_proxy_ips"])
	return validate(Config(**values))


def _check_host(name: str, host: str | None, *, optional: bool = False) -> None:
	if host is None and optional:
		return
	if not isinstance(host, str) or not host:
		raise ValueError(f"{name} is required")
	try:
		ipaddress.ip_address(host)
	except ValueError:
		if not _HOSTNAME.fullmatch(host) or ".." in host or host.endswith("."):
			raise ValueError(f"{name} must be an IPv4/IPv6 address or hostname")


def _check_bind_ip(name: str, value: str) -> None:
	try:
		ipaddress.ip_address(value)
	except ValueError as exc:
		raise ValueError(f"{name} must be an IP address") from exc


def _check_port(name: str, value: int) -> None:
	if not isinstance(value, int) or isinstance(value, bool) or not 1 <= value <= 65535:
		raise ValueError(f"{name} must be between 1 and 65535")


def validate(config: Config) -> Config:
	_check_host("radio_host", config.radio_host)
	try:
		radio_address = ipaddress.ip_address(config.radio_host)
	except ValueError as exc:
		raise ValueError("radio_host must be an IP address") from exc
	if config.rigctld_target_host:
		_check_host("rigctld_target_host", config.rigctld_target_host)
	for name in _PORTS:
		_check_port(name, getattr(config, name))
	for name in ("udp_bind_ip", "web_bind_ip", "rigctld_bind_ip"):
		_check_bind_ip(name, getattr(config, name))
	if ipaddress.ip_address(config.udp_bind_ip).version != radio_address.version:
		raise ValueError("udp_bind_ip must use the same address family as radio_host")
	if (not isinstance(config.radio_ws_path, str) or not config.radio_ws_path.startswith("/")
			or "?" in config.radio_ws_path or "#" in config.radio_ws_path):
		raise ValueError("radio_ws_path must be an absolute path without a query or fragment")
	if config.tls_mode not in ("off", "direct", "proxy"):
		raise ValueError("tls_mode must be off, direct, or proxy")
	if config.tls_mode == "direct":
		if not config.tls_cert or not config.tls_key:
			raise ValueError("tls_cert and tls_key are required when tls_mode is direct")
		for label, path in (("TLS certificate", config.tls_cert), ("TLS key", config.tls_key)):
			if not Path(path).is_file():
				raise ValueError(f"{label} file does not exist: {path}")
		try:
			context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
			context.load_cert_chain(config.tls_cert, config.tls_key)
		except (OSError, ssl.SSLError) as exc:
			raise ValueError(f"TLS certificate or key is invalid: {exc}") from None
	elif config.tls_cert or config.tls_key:
		raise ValueError("tls_cert and tls_key are only valid when tls_mode is direct")
	if config.auth_mode not in ("off", "local", "proxy"):
		raise ValueError("auth_mode must be off, local, or proxy")
	if config.auth_mode == "proxy" and not config.trusted_proxy_ips:
		raise ValueError("trusted_proxy_ips is required when auth_mode is proxy")
	for value in config.trusted_proxy_ips:
		try:
			ipaddress.ip_address(value)
		except ValueError as exc:
			raise ValueError(f"trusted proxy address is invalid: {value}") from exc
	if config.auth_mode == "local" and config.tls_mode == "off":
		try:
			if not ipaddress.ip_address(config.web_bind_ip).is_loopback:
				raise ValueError("local authentication on a network bind requires direct TLS or a TLS proxy")
		except ValueError as exc:
			if str(exc).startswith("local authentication"):
				raise
	if config.rigctld_target_host is None and config.rigctld_bind_port != 4532:
		# A non-default local port without a target usually indicates a misplaced setting.
		raise ValueError("rigctld_target_host is required when rigctld_bind_port is changed")
	return config
