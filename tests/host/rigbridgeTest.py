# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors

import asyncio
import base64
import gzip
import json
import socket
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from urllib.parse import urlsplit

from websockets.asyncio.server import serve
from websockets.asyncio.client import connect
from websockets.datastructures import Headers
from websockets.exceptions import ConnectionClosed
from websockets.http11 import Request, Response

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "rigbridge"))

from rigbridge.config import Config, load_config
from rigbridge.service import BrowserClient, RigBridge
from rigbridge.usrp import FRAME_SIZE, SAMPLES, pack_frame, parse_frame


class FakeTransport:
	def __init__(self):
		self.sent = []

	def sendto(self, data, address):
		self.sent.append((data, address))


class FakeConnection:
	def __init__(self, remote_address=("127.0.0.1", 12345)):
		self.remote_address = remote_address


class CaptureUdp(asyncio.DatagramProtocol):
	def __init__(self):
		self.frames = asyncio.Queue()

	def datagram_received(self, data, address):
		self.frames.put_nowait(data)


def free_port():
	with socket.socket() as sock:
		sock.bind(("127.0.0.1", 0))
		return sock.getsockname()[1]


class RigBridgeTests(unittest.IsolatedAsyncioTestCase):
	def setUp(self):
		self.config = Config(radio_host="192.0.2.1")
		self.bridge = RigBridge(self.config)
		self.fake_transport = FakeTransport()
		self.bridge.udp.transport = self.fake_transport

	def test_usrp_frame_matches_documented_shape(self):
		samples = tuple((n % 100) - 50 for n in range(SAMPLES))
		frame = pack_frame(17, True, samples)
		self.assertEqual(len(frame), FRAME_SIZE)
		self.assertEqual(frame[:4], b"USRP")
		self.assertEqual(parse_frame(frame), (17, True, samples))
		self.assertEqual(parse_frame(b"short"), None)

	def test_invalid_config_is_rejected(self):
		with self.assertRaisesRegex(ValueError, "between 1 and 65535"):
			load_config(None, {"radio_host": "192.0.2.1", "web_port": 65536})
		with self.assertRaisesRegex(ValueError, "absolute path"):
			load_config(None, {"radio_host": "192.0.2.1", "radio_ws_path": "ws"})
		with self.assertRaisesRegex(ValueError, "absolute path"):
			load_config(None, {"radio_host": "192.0.2.1", "radio_ws_path": 123})
		with self.assertRaisesRegex(ValueError, "trusted_proxy_ips is required"):
			load_config(None, {"radio_host": "192.0.2.1", "auth_mode": "proxy"})
		with self.assertRaisesRegex(ValueError, "radio_host must be an IP address"):
			load_config(None, {"radio_host": "radio.local"})
		with tempfile.TemporaryDirectory() as directory:
			cert = Path(directory) / "cert.pem"
			key = Path(directory) / "key.pem"
			cert.write_text("invalid certificate", encoding="ascii")
			key.write_text("invalid key", encoding="ascii")
			with self.assertRaisesRegex(ValueError, "TLS certificate or key is invalid"):
				load_config(None, {"radio_host": "192.0.2.1", "tls_mode": "direct",
								  "tls_cert": str(cert), "tls_key": str(key)})

	def test_index_is_same_origin_and_has_audio_script(self):
		for source in (
			"new WebSocket('ws://' + location.host + '/ws')",
			"new WebSocket('ws://'+location.host+'/ws')",
			'new WebSocket("ws://" + location.host + "/ws")',
		):
			with self.subTest(source=source):
				page = self.bridge._patch_page(f"<html lang=en><script>{source}</script>".encode())
				text = page.decode()
				self.assertIn("/ws?token=", text)
				self.assertIn("location.protocol === 'https:'", text)
				self.assertNotIn("new WebSocket('ws://'", text)
				self.assertIn('<script src="/rigbridge.js"></script>', text)
				self.assertIn('name="rigbridge-session"', text)

	async def test_usb_mode_switch_is_refused(self):
		request = Request("/api/usb?mode=serial", Headers([("Host", "localhost:8765")]))
		result = await self.bridge._process_request(FakeConnection(), request)
		self.assertIsNotNone(result)
		self.assertEqual(result.status_code, 403)

	async def test_pwa_manifest_and_icons_are_served(self):
		request = Request("/rigbridge-manifest.webmanifest", Headers([("Host", "localhost:8765")]))
		manifest_response = await self.bridge._process_request(FakeConnection(), request)
		self.assertEqual(manifest_response.status_code, 200)
		self.assertEqual(manifest_response.headers.get("Content-Type"), "application/manifest+json")
		manifest = json.loads(manifest_response.body)
		self.assertEqual(manifest["display"], "standalone")
		self.assertEqual({icon["sizes"] for icon in manifest["icons"]}, {"192x192", "512x512"})

		for path in ("/rigbridge-icon-192.png", "/rigbridge-icon-512.png", "/rigbridge-apple-touch-icon.png"):
			with self.subTest(path=path):
				request = Request(path, Headers([("Host", "localhost:8765")]))
				icon_response = await self.bridge._process_request(FakeConnection(), request)
				self.assertEqual(icon_response.status_code, 200)
				self.assertEqual(icon_response.headers.get("Content-Type"), "image/png")
				self.assertTrue(icon_response.body.startswith(b"\x89PNG\r\n\x1a\n"))

	def test_proxy_auth_accepts_only_trusted_peer_with_identity(self):
		bridge = RigBridge(Config(
			radio_host="192.0.2.1",
			auth_mode="proxy",
			trusted_proxy_ips=("127.0.0.1",),
		))
		identity = Headers([("X-Forwarded-User", "radio-operator")])
		self.assertIsNone(bridge._auth_response(FakeConnection(), identity))
		self.assertEqual(bridge._auth_response(FakeConnection(), Headers()).status_code, 401)
		untrusted = FakeConnection(("127.0.0.2", 12345))
		self.assertEqual(bridge._auth_response(untrusted, identity).status_code, 403)

	async def test_radio_api_rejects_cross_origin_requests(self):
		for headers in (
			Headers([("Host", "localhost:8765"), ("Origin", "https://evil.example"),
					 ("Sec-Fetch-Site", "cross-site")]),
			Headers([("Host", "localhost:8765"), ("Sec-Fetch-Site", "cross-site")]),
		):
			with self.subTest(headers=list(headers.raw_items())):
				request = Request("/api/aprsis?server=off", headers)
				result = await self.bridge._process_request(FakeConnection(), request)
				self.assertIsNotNone(result)
				self.assertEqual(result.status_code, 403)

		async def radio_api(path):
			return b"{}", "application/json"

		self.bridge._radio_http = radio_api
		request = Request("/api/aprsis", Headers([
			("Host", "localhost:8765"),
			("Origin", "http://localhost:8765"),
			("Sec-Fetch-Site", "same-origin"),
		]))
		result = await self.bridge._process_request(FakeConnection(), request)
		self.assertIsNotNone(result)
		self.assertEqual(result.status_code, 200)

	def test_local_auth_sets_and_validates_http_only_session(self):
		config = Config(radio_host="127.0.0.1", auth_mode="local")
		bridge = RigBridge(config, "correct horse battery staple")
		basic = "Basic " + base64.b64encode(b"radio:correct horse battery staple").decode()
		headers = Headers([("Authorization", basic)])
		self.assertIsNone(bridge._auth_response(FakeConnection(), headers))
		result = bridge._authenticated_response(200, b"ok", "text/plain", headers)
		cookie = result.headers.get("Set-Cookie")
		self.assertIn("HttpOnly", cookie)
		self.assertIn("SameSite=Strict", cookie)
		self.assertTrue(bridge._valid_session(cookie.split(";", 1)[0]))

	async def test_audio_is_accepted_only_while_controller_is_keyed(self):
		client = BrowserClient(FakeConnection(), "test-controller-token")
		client.controller = True
		self.bridge.hub.clients[client.connection] = client
		self.bridge.hub.connected = True
		self.bridge.hub.radio_control = True
		self.assertTrue(await self.bridge._set_ptt(client.token, True))
		pcm = struct.pack("<160h", *([1234] * SAMPLES))
		self.assertTrue(await self.bridge._audio_frame(client.token, pcm))
		sequence, keyup, samples = parse_frame(self.fake_transport.sent[-1][0])
		self.assertTrue(keyup)
		self.assertEqual(samples, (1234,) * SAMPLES)
		self.assertTrue(await self.bridge._set_ptt(client.token, False))
		self.assertFalse(await self.bridge._audio_frame(client.token, pcm))
		self.assertFalse(parse_frame(self.fake_transport.sent[-1][0])[1])

	async def test_repeated_press_cannot_restart_transmission_after_disconnect(self):
		client = BrowserClient(FakeConnection(), "test-controller-token")
		client.controller = True
		self.bridge.hub.clients[client.connection] = client
		self.bridge.hub.connected = self.bridge.hub.radio_control = True

		async def commands():
			yield "1"
			self.assertEqual(self.bridge.ptt_token, client.token)
			await self.bridge._radio_lost()
			yield "1"
			self.assertIsNone(self.bridge.ptt_token)
			yield "0"
			yield "1"
			self.assertEqual(self.bridge.ptt_token, client.token)

		await self.bridge._ptt_ws_client(commands(), client.token)
		self.assertIsNone(self.bridge.ptt_token)

	async def test_ptt_watchdog_unkeys_after_audio_stops(self):
		client = BrowserClient(FakeConnection(), "watchdog-controller-token")
		client.controller = True
		self.bridge.hub.clients[client.connection] = client
		self.bridge.hub.connected = True
		self.bridge.hub.radio_control = True
		await self.bridge._set_ptt(client.token, True)
		self.bridge.ptt_last -= 1
		watchdog = asyncio.create_task(self.bridge._ptt_watchdog())
		try:
			await asyncio.sleep(0.08)
			self.assertIsNone(self.bridge.ptt_token)
			self.assertFalse(parse_frame(self.fake_transport.sent[-1][0])[1])
		finally:
			watchdog.cancel()
			await asyncio.gather(watchdog, return_exceptions=True)

	async def test_control_hello_is_read_only_for_second_browser(self):
		first = BrowserClient(FakeConnection(), "first-browser-token")
		second = BrowserClient(FakeConnection(), "second-browser-token")
		first.controller = True
		self.bridge.hub.clients[first.connection] = first
		self.bridge.hub.clients[second.connection] = second
		await self.bridge.hub.broadcast(json.dumps({"hello": 1, "control": True, "ptt": 7}))
		self.assertTrue(json.loads(first.queue.get_nowait())["control"])
		self.assertFalse(json.loads(second.queue.get_nowait())["control"])

	async def test_websocket_fanout_audio_and_release_with_fake_radio(self):
		radio_port = free_port()
		web_port = free_port()
		udp_bind_port = free_port()
		usrp_port = free_port()
		radio_commands = asyncio.Queue()
		udp_capture = CaptureUdp()
		udp_server, _ = await asyncio.get_running_loop().create_datagram_endpoint(
			lambda: udp_capture, local_addr=("127.0.0.1", usrp_port)
		)

		async def radio_handler(ws):
			await ws.send(json.dumps({"hello": 1, "control": True, "ptt": 19, "audio": True,
				"keys": [19], "encoder": False}))
			try:
				async for command in ws:
					await radio_commands.put(command)
			except ConnectionClosed:
				pass

		async def radio_http(connection, request):
			if request.headers.get("Upgrade", "").lower() == "websocket":
				return None
			path = urlsplit(request.path).path
			if path == "/keys.json":
				body = gzip.compress(b'{"ptt":19}')
				return Response(200, "OK", Headers([
					("Content-Type", "application/json"), ("Content-Encoding", "gzip")]), body)
			return Response(200, "OK", Headers([("Content-Type", "text/html")]), b"<html lang=en></html>")

		radio_server = await serve(radio_handler, "127.0.0.1", radio_port, process_request=radio_http,
								  compression=None, ping_interval=None)
		config = Config(radio_host="127.0.0.1", radio_http_port=radio_port, usrp_port=usrp_port,
					udp_bind_ip="127.0.0.1", udp_bind_port=udp_bind_port, web_bind_ip="127.0.0.1", web_port=web_port)
		bridge = RigBridge(config)
		await bridge.start()
		token1 = "controller-token-123456"
		token2 = "viewer--token-123456789"
		origin = f"http://127.0.0.1:{web_port}"
		browser1 = browser2 = ptt = audio = None
		try:
			for _ in range(50):
				if bridge.hub.connected and bridge.hub.last_hello:
					break
				await asyncio.sleep(0.02)
			self.assertTrue(bridge.hub.connected)
			self.assertEqual((await bridge._radio_http("/keys.json"))[0], b'{"ptt":19}')
			browser1 = await connect(f"ws://127.0.0.1:{web_port}/ws?token={token1}", origin=origin, proxy=None)
			self.assertTrue(json.loads(await browser1.recv())["control"])
			browser2 = await connect(f"ws://127.0.0.1:{web_port}/ws?token={token2}", origin=origin, proxy=None)
			self.assertFalse(json.loads(await browser2.recv())["control"])
			await browser2.send("a1")
			self.assertEqual(await asyncio.wait_for(radio_commands.get(), 1), "a1")
			await browser2.send("a0")
			self.assertEqual(await asyncio.wait_for(radio_commands.get(), 1), "a0")
			await browser1.send("status?changes")
			self.assertEqual(await asyncio.wait_for(radio_commands.get(), 1), "status?changes")

			ptt = await connect(f"ws://127.0.0.1:{web_port}/ptt?token={token2}", origin=origin, proxy=None)
			await ptt.send("1")
			await asyncio.sleep(0.03)
			self.assertIsNone(bridge.ptt_token)
			await ptt.close()

			ptt = await connect(f"ws://127.0.0.1:{web_port}/ptt?token={token1}", origin=origin, proxy=None)
			audio = await connect(f"ws://127.0.0.1:{web_port}/audio?token={token1}", origin=origin, proxy=None)
			await ptt.send("1")
			for _ in range(50):
				if bridge.ptt_token == token1:
					break
				await asyncio.sleep(0.01)
			self.assertEqual(bridge.ptt_token, token1)
			await audio.send(struct.pack("<160h", *([321] * SAMPLES)))
			frame = parse_frame(await asyncio.wait_for(udp_capture.frames.get(), 1))
			while frame is not None and not frame[1]:
				frame = parse_frame(await asyncio.wait_for(udp_capture.frames.get(), 1))
			self.assertTrue(frame[1])
			self.assertEqual(frame[2], (321,) * SAMPLES)
			await ptt.send("0")
			unkey = parse_frame(await asyncio.wait_for(udp_capture.frames.get(), 1))
			self.assertFalse(unkey[1])
			await audio.send(struct.pack("<160h", *([999] * SAMPLES)))
			with self.assertRaises(asyncio.TimeoutError):
				await asyncio.wait_for(udp_capture.frames.get(), 0.1)

			await ptt.send("1")
			await asyncio.sleep(0.02)
			await audio.send(struct.pack("<160h", *([456] * SAMPLES)))
			self.assertTrue(parse_frame(await asyncio.wait_for(udp_capture.frames.get(), 1))[1])
			await ptt.send("1")
			radio_server.close()
			await radio_server.wait_closed()
			for _ in range(50):
				if not bridge.hub.connected:
					break
				await asyncio.sleep(0.02)
			self.assertFalse(bridge.hub.connected)
			self.assertIsNone(bridge.ptt_token)
			self.assertFalse(parse_frame(await asyncio.wait_for(udp_capture.frames.get(), 1))[1])
			await audio.send(struct.pack("<160h", *([789] * SAMPLES)))
			with self.assertRaises(asyncio.TimeoutError):
				await asyncio.wait_for(udp_capture.frames.get(), 0.1)
		finally:
			for ws in (audio, ptt, browser2, browser1):
				if ws is not None:
					await ws.close()
			await bridge.close()
			radio_server.close()
			await radio_server.wait_closed()
			udp_server.close()


if __name__ == "__main__":
	unittest.main()
