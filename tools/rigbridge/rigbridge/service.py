# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""HTTP, WebSocket, radio-control and USRP audio service for RigBridge."""

from __future__ import annotations

import asyncio
import base64
from dataclasses import dataclass, field
import hashlib
import hmac
import ipaddress
import json
import gzip
import logging
from pathlib import Path
import re
import secrets
import socket
import ssl
import struct
import time
from urllib.parse import parse_qs, urlsplit
import zlib

from websockets.asyncio.client import connect
from websockets.asyncio.server import ServerConnection, serve
from websockets.exceptions import ConnectionClosed
from websockets.http11 import Response
from websockets.datastructures import Headers

from .config import Config
from .usrp import SAMPLES, pack_frame, parse_frame


LOG = logging.getLogger("rigbridge")
STATIC_DIR = Path(__file__).with_name("static")
SESSION_COOKIE = "rigbridge_session"
SESSION_TTL = 12 * 60 * 60
QUEUE_DEPTH = 24
PTT_TIMEOUT = 0.35
MAX_HTTP_BODY = 2 * 1024 * 1024
PTT_COMMAND = re.compile(r"^[du](-?\d+)$")
PWA_MANIFEST = json.dumps({
	"id": "/",
	"name": "RadioFoundry RigBridge",
	"short_name": "RigBridge",
	"description": "RadioFoundry radio control and live microphone PTT",
	"start_url": "/",
	"scope": "/",
	"display": "standalone",
	"background_color": "#eef0f2",
	"theme_color": "#f2601f",
	"icons": [
		{"src": "/rigbridge-icon-192.png", "sizes": "192x192", "type": "image/png", "purpose": "any"},
		{"src": "/rigbridge-icon-512.png", "sizes": "512x512", "type": "image/png", "purpose": "any"},
	],
}, separators=(",", ":")).encode("utf-8")
STATIC_ROUTES = {
	"/rigbridge.js": ("bridge.js", "text/javascript; charset=utf-8"),
	"/rigbridge-audio-worklet.js": ("audio_worklet.js", "text/javascript; charset=utf-8"),
	"/rigbridge-icon-192.png": ("icons/rigbridge-192.png", "image/png"),
	"/rigbridge-icon-512.png": ("icons/rigbridge-512.png", "image/png"),
	"/rigbridge-apple-touch-icon.png": ("icons/rigbridge-apple-touch-icon.png", "image/png"),
}


@dataclass
class BrowserClient:
	connection: ServerConnection
	token: str
	queue: asyncio.Queue[str | bytes] = field(default_factory=lambda: asyncio.Queue(QUEUE_DEPTH))
	controller: bool = False


class UdpProtocol(asyncio.DatagramProtocol):
	def __init__(self, radio_host: str, radio_port: int) -> None:
		self.radio_ip = ipaddress.ip_address(radio_host)
		self.radio_port = radio_port
		self.transport: asyncio.DatagramTransport | None = None
		self.last_rx = 0.0
		self.rx_frames = 0

	def connection_made(self, transport: asyncio.BaseTransport) -> None:
		self.transport = transport  # type: ignore[assignment]

	def datagram_received(self, data: bytes, addr: tuple) -> None:
		try:
			if ipaddress.ip_address(addr[0]) != self.radio_ip or addr[1] != self.radio_port:
				return
		except ValueError:
			return
		if parse_frame(data) is not None:
			self.last_rx = time.monotonic()
			self.rx_frames += 1

	def error_received(self, exc: Exception) -> None:
		LOG.warning("USRP UDP error: %s", exc)


class RadioHub:
	"""Keep one radio WebSocket and fan its frames out to browser sessions."""

	def __init__(self, config: Config, on_radio_lost) -> None:
		self.config = config
		self.on_radio_lost = on_radio_lost
		self.clients: dict[ServerConnection, BrowserClient] = {}
		self.upstream = None
		self.upstream_lock = asyncio.Lock()
		self.connected = False
		self.radio_control = False
		self.last_hello: dict | None = None
		self.ptt_bit = -1
		self.retry_in = 1.0
		self.retry_at = 0.0
		self.listen_clients: set[str] = set()
		self.screen_clients: set[str] = set()

	@property
	def controller_token(self) -> str | None:
		for client in self.clients.values():
			if client.controller:
				return client.token
		return None

	def is_controller(self, token: str) -> bool:
		return self.radio_control and any(c.token == token and c.controller for c in self.clients.values())

	async def run(self) -> None:
		host = self.config.radio_host or ""
		if ":" in host and not host.startswith("["):
			host = f"[{host}]"
		uri = f"ws://{host}:{self.config.radio_http_port}{self.config.radio_ws_path}"
		while True:
			try:
				async with connect(uri, proxy=None, open_timeout=5, ping_interval=10, ping_timeout=10,
				                   max_size=1024 * 1024, max_queue=8, write_limit=8192,
				                   logger=logging.getLogger("rigbridge.websocket.client")) as ws:
					self.upstream = ws
					self.connected = True
					self.retry_in = 1.0
					LOG.info("Radio control WebSocket connected")
					async for message in ws:
						await self.broadcast(message)
			except asyncio.CancelledError:
				raise
			except Exception as exc:
				if self.connected:
					LOG.warning("Radio control WebSocket lost: %s", exc)
				else:
					LOG.info("Radio control WebSocket unavailable: %s", exc)
			finally:
				if self.connected:
					await self.on_radio_lost()
				self.connected = False
				self.radio_control = False
				self.last_hello = None
				self.upstream = None
				self.retry_at = time.monotonic() + self.retry_in
				self.retry_in = min(30.0, self.retry_in * 2)
			await asyncio.sleep(max(0.0, self.retry_at - time.monotonic()))

	async def send(self, message: str | bytes) -> bool:
		ws = self.upstream
		if not self.connected or ws is None:
			return False
		try:
			async with self.upstream_lock:
				await ws.send(message)
			return True
		except ConnectionClosed:
			return False

	async def broadcast(self, message: str | bytes) -> None:
		if isinstance(message, str):
			try:
				row = json.loads(message)
			except (ValueError, TypeError):
				row = None
			if isinstance(row, dict) and row.get("hello"):
				self.last_hello = row
				self.radio_control = bool(row.get("control"))
				self.ptt_bit = int(row.get("ptt", -1))
				if self.listen_clients:
					await self.send("a1")
				if self.screen_clients:
					await self.send("s1")
		for client in list(self.clients.values()):
			out = message
			if isinstance(message, str) and self.last_hello is not None:
				try:
					row = json.loads(message)
				except (ValueError, TypeError):
					row = None
				if isinstance(row, dict) and row.get("hello"):
					row["control"] = bool(self.radio_control and client.controller)
					out = json.dumps(row, separators=(",", ":"))
			try:
				client.queue.put_nowait(out)
			except asyncio.QueueFull:
				LOG.warning("Closing a slow browser WebSocket client")
				asyncio.create_task(client.connection.close(1013, "browser is too slow"))

	async def attach(self, connection: ServerConnection, token: str) -> BrowserClient:
		client = BrowserClient(connection=connection, token=token)
		client.controller = not any(row.controller for row in self.clients.values())
		self.clients[connection] = client
		if self.last_hello is not None:
			row = dict(self.last_hello)
			row["control"] = bool(self.radio_control and client.controller)
			client.queue.put_nowait(json.dumps(row, separators=(",", ":")))
		return client

	async def detach(self, connection: ServerConnection) -> None:
		client = self.clients.pop(connection, None)
		if client is None:
			return
		if client.controller:
			await self.on_radio_lost()
			for next_client in self.clients.values():
				next_client.controller = True
				if self.last_hello is not None:
					row = dict(self.last_hello)
					row["control"] = bool(self.radio_control)
					try:
						next_client.queue.put_nowait(json.dumps(row, separators=(",", ":")))
					except asyncio.QueueFull:
						pass
				break
		if client.token in self.listen_clients:
			self.listen_clients.discard(client.token)
			if not self.listen_clients:
				await self.send("a0")
		if client.token in self.screen_clients:
			self.screen_clients.discard(client.token)
			if not self.screen_clients:
				await self.send("s0")

	async def browser_command(self, client: BrowserClient, message: str) -> None:
		if message in ("a1", "a0"):
			was_on = bool(self.listen_clients)
			if message == "a1":
				self.listen_clients.add(client.token)
			else:
				self.listen_clients.discard(client.token)
			if was_on != bool(self.listen_clients):
				await self.send("a1" if self.listen_clients else "a0")
			return
		if message in ("s1", "s0"):
			was_on = bool(self.screen_clients)
			if message == "s1":
				self.screen_clients.add(client.token)
			else:
				self.screen_clients.discard(client.token)
			if was_on != bool(self.screen_clients):
				await self.send("s1" if self.screen_clients else "s0")
			return
		if not self.connected:
			return
		if client.controller:
			match = PTT_COMMAND.match(message)
			if match and int(match.group(1)) == self.ptt_bit:
				return
			await self.send(message)
		elif message in ("status", "status?changes"):
			await self.send(message)


class RigBridge:
	def __init__(self, config: Config, password: str | None = None) -> None:
		self.config = config
		self.password = password
		self.session_secret = secrets.token_bytes(32)
		self.udp = UdpProtocol(config.radio_host or "", config.usrp_port)
		self.udp_transport: asyncio.DatagramTransport | None = None
		self.sequence = 0
		self.ptt_token: str | None = None
		self.ptt_last = 0.0
		self.ptt_task: asyncio.Task | None = None
		self.hub = RadioHub(config, self._radio_lost)
		self.web_server = None
		self.rigctld_server: asyncio.AbstractServer | None = None
		self.active_audio: set[str] = set()
		self.background_tasks: set[asyncio.Task] = set()

	async def start(self) -> None:
		logging.getLogger("rigbridge.websocket.server").setLevel(logging.WARNING)
		logging.getLogger("rigbridge.websocket.client").setLevel(logging.WARNING)
		ssl_context = None
		if self.config.tls_mode == "direct":
			ssl_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
			ssl_context.load_cert_chain(self.config.tls_cert, self.config.tls_key)
		family = socket.AF_INET6 if ":" in (self.config.radio_host or "") else socket.AF_INET
		loop = asyncio.get_running_loop()
		self.udp_transport, _ = await loop.create_datagram_endpoint(
			lambda: self.udp,
			local_addr=(self.config.udp_bind_ip, self.config.udp_bind_port),
			family=family,
		)
		if self.udp.transport is not None:
			self.udp.transport.sendto(pack_frame(self._next_sequence(), False),
								 (self.config.radio_host, self.config.usrp_port))
		self.ptt_task = asyncio.create_task(self._ptt_watchdog(), name="rigbridge-ptt-watchdog")
		self.web_server = await serve(
			self._websocket_handler,
			self.config.web_bind_ip,
			self.config.web_port,
			process_request=self._process_request,
			ssl=ssl_context,
			compression=None,
			open_timeout=10,
			ping_interval=20,
			ping_timeout=20,
			max_size=1024 * 1024,
			max_queue=8,
			write_limit=8192,
			server_header="RigBridge",
			logger=logging.getLogger("rigbridge.websocket.server"),
		)
		if self.config.rigctld_target_host:
			self.rigctld_server = await asyncio.start_server(
				self._rigctld_client, self.config.rigctld_bind_ip, self.config.rigctld_bind_port
			)
		self.background_tasks.add(asyncio.create_task(self.hub.run(), name="rigbridge-radio-websocket"))
		if self.config.auth_mode == "off" and not ipaddress.ip_address(self.config.web_bind_ip).is_loopback:
			LOG.warning("Authentication is off on a network bind; any reachable browser can control the radio")
		if not ipaddress.ip_address(self.config.rigctld_bind_ip).is_loopback and self.config.rigctld_target_host:
			LOG.warning("rigctld relay is exposed on a network bind and has no authentication")
		LOG.info("RigBridge listening on %s:%d (TLS mode: %s, auth mode: %s)",
				 self.config.web_bind_ip, self.config.web_port, self.config.tls_mode, self.config.auth_mode)

	async def close(self) -> None:
		await self._unkey("shutdown")
		for task in self.background_tasks:
			task.cancel()
		if self.background_tasks:
			await asyncio.gather(*self.background_tasks, return_exceptions=True)
		if self.ptt_task is not None:
			self.ptt_task.cancel()
			await asyncio.gather(self.ptt_task, return_exceptions=True)
		if self.web_server is not None:
			self.web_server.close()
			await self.web_server.wait_closed()
		if self.rigctld_server is not None:
			self.rigctld_server.close()
			await self.rigctld_server.wait_closed()
		if self.udp_transport is not None:
			self.udp_transport.close()

	def _next_sequence(self) -> int:
		value = self.sequence
		self.sequence = (self.sequence + 1) & 0xFFFFFFFF
		return value

	def _send_udp(self, data: bytes) -> None:
		if self.udp.transport is None:
			return
		try:
			self.udp.transport.sendto(data, (self.config.radio_host, self.config.usrp_port))
		except OSError as exc:
			LOG.warning("USRP UDP send failed: %s", exc)

	async def _unkey(self, reason: str) -> None:
		if self.ptt_token is not None:
			self.ptt_token = None
			self.ptt_last = 0.0
			self._send_udp(pack_frame(self._next_sequence(), False))
			LOG.info("Microphone PTT off (%s)", reason)

	async def _radio_lost(self) -> None:
		await self._unkey("radio WebSocket lost")

	async def _ptt_watchdog(self) -> None:
		while True:
			await asyncio.sleep(0.05)
			if self.ptt_token is not None and time.monotonic() - self.ptt_last > PTT_TIMEOUT:
				await self._unkey("Microphone audio timed out")

	async def _set_ptt(self, token: str, keyed: bool) -> bool:
		if not self.hub.is_controller(token) or not self.hub.connected:
			return False
		if keyed:
			if self.ptt_token not in (None, token):
				return False
			if self.ptt_token is None:
				LOG.info("Microphone PTT on")
			self.ptt_token = token
			self.ptt_last = time.monotonic()
		else:
			if self.ptt_token == token:
				await self._unkey("browser released PTT")
		return True

	async def _audio_frame(self, token: str, data: bytes) -> bool:
		if len(data) != SAMPLES * 2:
			return False
		if self.ptt_token != token or not self.hub.is_controller(token) or not self.hub.connected:
			return False
		try:
			samples = struct_unpack_pcm(data)
		except ValueError:
			return False
		self.ptt_last = time.monotonic()
		self._send_udp(pack_frame(self._next_sequence(), True, samples))
		return True

	async def _process_request(self, connection: ServerConnection, request) -> Response | None:
		parts = urlsplit(request.path)
		path = parts.path
		if path in ("/ws", "/audio", "/ptt"):
			if request.method != "GET":
				return response(405, b"WebSocket endpoints require GET\n", "text/plain; charset=utf-8")
			if not self._same_origin(request.headers):
				return response(403, b"Cross-origin WebSocket request refused\n", "text/plain; charset=utf-8")
			return self._auth_response(connection, request.headers)
		if request.method not in ("GET", "HEAD"):
			return response(405, b"Only GET and HEAD are supported\n", "text/plain; charset=utf-8")
		if path.startswith("/api/") and not self._same_origin(request.headers, require_browser_context=True):
			return response(403, b"Cross-origin radio API request refused\n", "text/plain; charset=utf-8")
		auth = self._auth_response(connection, request.headers)
		if auth is not None:
			return auth
		if path == "/healthz":
			query = parse_qs(parts.query)
			token = query.get("token", [""])[0]
			body = json.dumps(self._health(token), separators=(",", ":")).encode()
			return self._authenticated_response(200, b"" if request.method == "HEAD" else body,
											"application/json; charset=utf-8", request.headers)
		if path == "/rigbridge-manifest.webmanifest":
			return self._authenticated_response(200, b"" if request.method == "HEAD" else PWA_MANIFEST,
											"application/manifest+json", request.headers)
		if path in STATIC_ROUTES:
			name, content_type = STATIC_ROUTES[path]
			return self._static_response(name, request.headers, request.method == "HEAD", content_type)
		if path == "/" or path == "/index.html":
			result = await self._radio_http("/")
			body = result[0] if result is not None else self._source_page()
			if body is None:
				body = offline_page()
			body = self._patch_page(body)
			return self._authenticated_response(200, b"" if request.method == "HEAD" else body,
											"text/html; charset=utf-8", request.headers)
		if path == "/api/usb" and parse_qs(parts.query).get("mode") == ["serial"]:
			return self._authenticated_response(403, b"USB mode switching is disabled through RigBridge\n",
														 "text/plain; charset=utf-8", request.headers)
		result = await self._radio_http(request.path)
		if result is None:
			return self._authenticated_response(503, b"Radio is not connected\n", "text/plain; charset=utf-8", request.headers)
		body, content_type = result
		return self._authenticated_response(200, b"" if request.method == "HEAD" else body,
										content_type or self._radio_content_type(body), request.headers)

	def _same_origin(self, headers: Headers, *, require_browser_context: bool = False) -> bool:
		fetch_site = headers.get("Sec-Fetch-Site", "").lower()
		if fetch_site in ("cross-site", "same-site"):
			return False
		origin = headers.get("Origin")
		if origin:
			try:
				parts = urlsplit(origin)
				host = headers.get("Host", "").lower()
				return parts.scheme == ("https" if self.config.tls_mode != "off" else "http") and parts.netloc.lower() == host
			except ValueError:
				return False
		return not require_browser_context or fetch_site == "same-origin"

	def _health(self, token: str) -> dict:
		last_rx_age = time.monotonic() - self.udp.last_rx if self.udp.last_rx else None
		return {
			"radio_control": "connected" if self.hub.connected else "disconnected",
			"radio_control_allowed": self.hub.radio_control,
			"browser_clients": len(self.hub.clients),
			"controller": self.hub.is_controller(token),
			"ptt": self.ptt_token == token and bool(token),
			"audio_udp": "reply_seen" if last_rx_age is not None and last_rx_age < 5 else "inferred",
			"audio_udp_last_reply_age_s": round(last_rx_age, 1) if last_rx_age is not None else None,
		}

	def _auth_response(self, connection: ServerConnection, headers: Headers) -> Response | None:
		if self.config.auth_mode == "off":
			return None
		if self.config.auth_mode == "proxy":
			remote = connection.remote_address[0] if connection.remote_address else ""
			if remote not in self.config.trusted_proxy_ips:
				return response(403, b"Authentication headers are accepted only from a trusted proxy\n",
							   "text/plain; charset=utf-8")
			if not headers.get("X-Forwarded-User", "").strip():
				return response(401, b"Proxy authentication is required\n", "text/plain; charset=utf-8")
			return None
		if self._valid_session(headers.get("Cookie", "")):
			return None
		if self._valid_basic(headers.get("Authorization", "")):
			return None
		return Response(401, "Unauthorized", Headers([
			("WWW-Authenticate", f'Basic realm="{self.config.auth_username}", charset="UTF-8"'),
			("Content-Type", "text/plain; charset=utf-8"),
			("Cache-Control", "no-store"),
		]), b"RigBridge login required\n")

	def _valid_basic(self, value: str) -> bool:
		if not value.startswith("Basic ") or self.password is None:
			return False
		try:
			user, password = base64.b64decode(value[6:], validate=True).decode("utf-8").split(":", 1)
		except (ValueError, UnicodeDecodeError):
			return False
		return hmac.compare_digest(user, self.config.auth_username) and hmac.compare_digest(password, self.password)

	def _valid_session(self, cookie: str) -> bool:
		for item in cookie.split(";"):
			name, sep, value = item.strip().partition("=")
			if not sep or name != SESSION_COOKIE:
				continue
			try:
				issued, nonce, signature = value.split(".", 2)
				issued_at = int(issued)
			except (ValueError, TypeError):
				return False
			if time.time() - issued_at > SESSION_TTL or issued_at > time.time() + 60:
				return False
			message = f"{self.config.auth_username}.{issued}.{nonce}".encode()
			expected = hmac.new(self.session_secret, message, hashlib.sha256).hexdigest()
			return hmac.compare_digest(signature, expected)
		return False

	def _authenticated_response(self, status: int, body: bytes, content_type: str, request_headers: Headers) -> Response:
		headers = [
			("Content-Type", content_type),
			("Cache-Control", "no-store"),
			("X-Content-Type-Options", "nosniff"),
			("Referrer-Policy", "no-referrer"),
		]
		if self.config.auth_mode == "local" and self._valid_basic(request_headers.get("Authorization", "")):
			issued = str(int(time.time()))
			nonce = secrets.token_urlsafe(16)
			message = f"{self.config.auth_username}.{issued}.{nonce}".encode()
			signature = hmac.new(self.session_secret, message, hashlib.sha256).hexdigest()
			attrs = f"{SESSION_COOKIE}={issued}.{nonce}.{signature}; Path=/; HttpOnly; SameSite=Strict; Max-Age={SESSION_TTL}"
			if self.config.tls_mode != "off":
				attrs += "; Secure"
			headers.append(("Set-Cookie", attrs))
		return Response(status, "OK" if status == 200 else "Error", Headers(headers), body)

	def _static_response(self, name: str, request_headers: Headers, head: bool = False,
					 content_type: str = "text/javascript; charset=utf-8") -> Response:
		try:
			body = (STATIC_DIR / name).read_bytes()
		except OSError:
			return self._authenticated_response(404, b"RigBridge asset not found\n", "text/plain; charset=utf-8", request_headers)
		return self._authenticated_response(200, b"" if head else body, content_type, request_headers)

	def _source_page(self) -> bytes | None:
		path = Path(__file__).resolve().parents[3] / "core" / "net" / "webctl_assets" / "index.html"
		try:
			return path.read_bytes()
		except OSError:
			return None

	def _patch_page(self, body: bytes) -> bytes:
		token = secrets.token_urlsafe(18)
		page = body.decode("utf-8", "replace")
		control_socket = (
			"new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws?token="
			+ token + "')"
		)
		page = re.sub(
			r"new\s+WebSocket\(\s*(['\"])ws://\1\s*\+\s*location\.host\s*\+\s*(['\"])/ws\2\s*\)",
			lambda _: control_socket,
			page,
		)
		meta = f'<meta name="rigbridge-session" content="{token}">'
		if "name=\"rigbridge-session\"" not in page:
			match = re.search(r"<html\b[^>]*>", page, flags=re.IGNORECASE)
			if match:
				page = page[:match.end()] + meta + page[match.end():]
			else:
				page = meta + page
		if "rel=\"manifest\"" not in page.lower() and "rel='manifest'" not in page.lower():
			pwa_head = (
				'<link rel="manifest" href="/rigbridge-manifest.webmanifest">'
				'<link rel="apple-touch-icon" href="/rigbridge-apple-touch-icon.png">'
				'<meta name="theme-color" content="#f2601f">'
				'<meta name="apple-mobile-web-app-capable" content="yes">'
				'<meta name="apple-mobile-web-app-title" content="RigBridge">'
			)
			match = re.search(r"<html\b[^>]*>", page, flags=re.IGNORECASE)
			if match:
				page = page[:match.end()] + pwa_head + page[match.end():]
		if "/rigbridge.js" not in page:
			page += '\n<script src="/rigbridge.js"></script>\n'
		return page.encode("utf-8")

	async def _radio_http(self, path: str) -> tuple[bytes, str | None] | None:
		if not path.startswith("/") or "\r" in path or "\n" in path:
			return b"Invalid radio request path"
		try:
			reader, writer = await asyncio.wait_for(
				asyncio.open_connection(self.config.radio_host, self.config.radio_http_port), timeout=3
			)
		except (OSError, asyncio.TimeoutError):
			return None
		try:
			request = (f"GET {path} HTTP/1.0\r\nHost: {self.config.radio_host}\r\n"
					   "Connection: close\r\nUser-Agent: RigBridge\r\n\r\n").encode("ascii", "strict")
			writer.write(request)
			await writer.drain()
			chunks = []
			size = 0
			while chunk := await asyncio.wait_for(reader.read(65536), timeout=5):
				size += len(chunk)
				if size > MAX_HTTP_BODY + 65536:
					return None
				chunks.append(chunk)
			data = b"".join(chunks)
			if not data:
				return None
			head, sep, content = data.partition(b"\r\n\r\n")
			if not sep or not head.startswith(b"HTTP/"):
				return None
			try:
				status = int(head.split(b" ", 2)[1])
			except (ValueError, IndexError):
				return None
			if status < 200 or status >= 300:
				return None
			headers = {}
			for line in head.split(b"\r\n")[1:]:
				name, sep, value = line.partition(b":")
				if sep:
					headers[name.decode("ascii", "ignore").lower()] = value.strip().decode("latin-1")
			if headers.get("content-encoding", "").lower() == "gzip":
				content = gzip.decompress(content)
			content_type = headers.get("content-type")
			return content, content_type
		except (OSError, asyncio.TimeoutError, UnicodeEncodeError, EOFError, zlib.error):
			return None
		finally:
			writer.close()
			try:
				await writer.wait_closed()
			except OSError:
				pass

	def _radio_content_type(self, body: bytes) -> str:
		if body.startswith(b"BM"):
			return "image/bmp"
		if body.lstrip().startswith(b"{"):
			return "application/json; charset=utf-8"
		if body.lstrip().startswith(b"<svg") or b"<svg " in body[:512]:
			return "image/svg+xml; charset=utf-8"
		if body.lstrip().startswith(b"<!DOCTYPE") or body.lstrip().startswith(b"<html"):
			return "text/html; charset=utf-8"
		return "application/octet-stream"

	async def _websocket_handler(self, connection: ServerConnection) -> None:
		parts = urlsplit(connection.request.path)
		query = parse_qs(parts.query)
		token = query.get("token", [""])[0]
		if not re.fullmatch(r"[A-Za-z0-9_-]{16,64}", token):
			await connection.close(1008, "missing browser session")
			return
		if parts.path == "/ws":
			await self._radio_ws_client(connection, token)
		elif parts.path == "/ptt":
			await self._ptt_ws_client(connection, token)
		elif parts.path == "/audio":
			await self._audio_ws_client(connection, token)
		else:
			await connection.close(1008, "unknown WebSocket endpoint")

	async def _radio_ws_client(self, connection: ServerConnection, token: str) -> None:
		client = await self.hub.attach(connection, token)
		writer = asyncio.create_task(self._client_writer(client))
		try:
			async for message in connection:
				if not isinstance(message, str):
					continue
				await self.hub.browser_command(client, message)
		except ConnectionClosed:
			pass
		finally:
			writer.cancel()
			await self.hub.detach(connection)

	async def _client_writer(self, client: BrowserClient) -> None:
		try:
			while True:
				message = await client.queue.get()
				await client.connection.send(message)
		except (ConnectionClosed, asyncio.CancelledError):
			return

	async def _ptt_ws_client(self, connection: ServerConnection, token: str) -> None:
		pressed = False
		try:
			async for message in connection:
				if message == "1" and not pressed:
					pressed = True
					await self._set_ptt(token, True)
				elif message == "0":
					pressed = False
					await self._set_ptt(token, False)
		except ConnectionClosed:
			pass
		finally:
			await self._set_ptt(token, False)

	async def _audio_ws_client(self, connection: ServerConnection, token: str) -> None:
		if token in self.active_audio:
			await connection.close(1013, "microphone stream is already open")
			return
		self.active_audio.add(token)
		try:
			async for message in connection:
				if isinstance(message, bytes):
					await self._audio_frame(token, message)
		except ConnectionClosed:
			pass
		finally:
			self.active_audio.discard(token)
			await self._set_ptt(token, False)

	async def _rigctld_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
		remote = writer.get_extra_info("peername")
		try:
			radio_reader, radio_writer = await asyncio.wait_for(
				asyncio.open_connection(self.config.rigctld_target_host, self.config.rigctld_target_port), timeout=3
			)
		except (OSError, asyncio.TimeoutError):
			writer.close()
			await writer.wait_closed()
			return
		LOG.info("rigctld client connected from %s", remote)

		async def copy(source: asyncio.StreamReader, target: asyncio.StreamWriter) -> None:
			try:
				while data := await source.read(4096):
					target.write(data)
					await target.drain()
			except (ConnectionError, OSError):
				pass
			finally:
				target.close()

		await asyncio.gather(copy(reader, radio_writer), copy(radio_reader, writer), return_exceptions=True)
		LOG.info("rigctld client disconnected")


def response(status: int, body: bytes, content_type: str) -> Response:
	phrase = {200: "OK", 401: "Unauthorized", 403: "Forbidden", 404: "Not Found", 405: "Method Not Allowed",
			  503: "Service Unavailable"}.get(status, "Error")
	return Response(status, phrase, Headers([
		("Content-Type", content_type),
		("Cache-Control", "no-store"),
		("X-Content-Type-Options", "nosniff"),
	]), body)


def offline_page() -> bytes:
	return b"""<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">
<title>RigBridge</title><body style=\"font:16px system-ui;margin:2rem\"><h1>RigBridge</h1>
<p>Radio not connected. RigBridge is retrying automatically.</p><main><div id=radio></div><div id=side></div></main></body>"""


def struct_unpack_pcm(data: bytes) -> tuple[int, ...]:
	if len(data) != SAMPLES * 2:
		raise ValueError("bad PCM frame length")
	return struct.unpack("<160h", data)
