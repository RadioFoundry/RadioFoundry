// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

(() => {
	'use strict';
	const token = document.querySelector('meta[name="rigbridge-session"]')?.content || '';
	const cookieKey = 'rigbridge-' + location.host.replace(/[^A-Za-z0-9_-]/g, '_');
	const cookieGet = name => {
		const row = document.cookie.split('; ').find(x => x.startsWith(name + '='));
		if (!row) return null;
		try { return decodeURIComponent(row.slice(name.length + 1)); } catch (_) { return null; }
	};
	const cookieSet = (name, value) => {
		document.cookie = name + '=' + encodeURIComponent(value) + '; Path=/; Max-Age=31536000; SameSite=Lax' +
			(location.protocol === 'https:' ? '; Secure' : '');
	};
	const clamp = (n, low, high) => Math.max(low, Math.min(high, Number(n)));
	const q = (name, root = document) => root.querySelector(name);
	const mount = () => {
		const side = q('#side');
		if (!side || q('#rigbridge')) return false;
		const box = document.createElement('section');
		box.id = 'rigbridge';
		box.innerHTML = `
			<style>
				#rigbridge{display:grid;gap:10px;background:var(--c,#fff);border:1px solid var(--l,#ddd);border-radius:12px;padding:14px}
				#radio svg{touch-action:pan-y}
				#rigbridge .rb-row{display:flex;align-items:center;gap:10px;flex-wrap:wrap}
				#rigbridge .rb-state{font-size:13px;color:var(--m,#666)}
				#rigbridge .rb-state[data-ok="1"]{color:var(--g,#198c41)}
				#rigbridge button{min-height:58px;font-weight:700;font-size:17px;font-variant-numeric:tabular-nums;touch-action:none;user-select:none;-webkit-user-select:none}
				#rigbridge button[aria-pressed="true"]{background:var(--r,#d4282f);color:#fff}
				#rigbridge input[type=range]{accent-color:var(--a,#1f6fd1);min-width:120px;flex:1}
				#rigbridge meter{width:100%;height:12px}
				#rigbridge .rb-over{color:var(--r,#d4282f);font-weight:700}
			</style>
			<strong>Live microphone</strong>
			<div class="rb-row"><span id="rb-radio" class="rb-state">Checking radio connection</span><span id="rb-audio" class="rb-state">Audio idle</span></div>
			<button id="rb-ptt" type="button" aria-label="Browser microphone PTT, hold to transmit" aria-pressed="false">Browser mic PTT · hold to talk</button>
			<label class="rb-row">Microphone gain <input id="rb-gain" type="range" min="0" max="2" step="0.05" aria-label="Microphone gain"><output id="rb-gain-value"></output></label>
			<div class="rb-row"><meter id="rb-meter" min="0" max="1" low="0.65" high="0.9" optimum="0.45" value="0"></meter><span id="rb-over" class="rb-over" hidden>Clipping</span></div>
			<div class="rb-row"><span class="rb-state">Listen level · before playback volume</span><meter id="rb-listen-meter" min="0" max="1" value="0" aria-label="Radio receive audio level before playback volume"></meter></div>
			<p class="rb-state">Hold this button or Space to stream browser microphone audio. PTT ends when this page is hidden or the connection closes.</p>`;
		q('#ptt')?.setAttribute('hidden', '');
		side.prepend(box);
		return true;
	};
	if (!mount()) {
		const observer = new MutationObserver(() => { if (mount()) observer.disconnect(); });
		observer.observe(document.documentElement, {childList: true, subtree: true});
	}
	const hideRadioPtt = () => {
		const button = q('#ptt');
		if (button && !button.hidden) button.hidden = true;
	};
	const radioSide = q('#side');
	if (radioSide) new MutationObserver(hideRadioPtt).observe(radioSide,
		{attributes: true, attributeFilter: ['hidden'], childList: true, subtree: true});
	hideRadioPtt();
	const relabelPttShortcut = () => {
		for (const item of q('#help')?.children || []) {
			const key = item.querySelector('kbd');
			const label = item.lastChild;
			if (key?.textContent.trim() === 'Space' && label?.nodeType === Node.TEXT_NODE &&
				label.textContent.trim() === 'hold to talk') label.textContent = 'mic PTT';
		}
	};
	const help = q('#help');
	if (help) new MutationObserver(relabelPttShortcut).observe(help,
		{childList: true, characterData: true, subtree: true});
	relabelPttShortcut();

	const state = {wanted: false, keyed: false, stream: null, context: null, source: null, gain: null, node: null,
		pttSocket: null, audioSocket: null, controller: false, radioConnected: false};
	let activePointerId = null;
	let keyboardPtt = null;
	let result = '';
	let frames = 0;
	let keyedAt = 0;
	let pttTimer = 0;
	const radioKeyPointers = new Map();
	document.addEventListener('pointerdown', event => {
		if (!event.isPrimary || (event.button !== undefined && event.button !== 0)) return;
		const key = event.target instanceof Element ? event.target.closest('.k') : null;
		if (key && key.id !== 'ptt') radioKeyPointers.set(event.pointerId, key);
	}, true);
	const endRadioKeyPointer = event => {
		const key = radioKeyPointers.get(event.pointerId);
		if (!key) return;
		radioKeyPointers.delete(event.pointerId);
		if (event.type !== 'lostpointercapture' && (key === event.target || key.contains(event.target))) return;
		const handler = event.type === 'pointerup' ? key.onpointerup : key.onpointercancel;
		if (typeof handler === 'function') handler.call(key, event);
	};
	document.addEventListener('pointerup', endRadioKeyPointer, true);
	document.addEventListener('pointercancel', endRadioKeyPointer, true);
	document.addEventListener('lostpointercapture', endRadioKeyPointer, true);
	const wsUrl = path => (location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + path + '?token=' + encodeURIComponent(token);
	const setState = (id, text, good) => {
		const node = q(id);
		if (!node) return;
		node.textContent = text;
		if (good !== undefined) node.dataset.ok = good ? '1' : '0';
	};
	const setIdleStatus = () => {
		if (!state.radioConnected) setState('#rb-audio', 'PTT unavailable · radio disconnected', false);
		else if (!state.controller) setState('#rb-audio', 'PTT unavailable · browser is read-only', false);
		else if (!state.pttSocket || state.pttSocket.readyState !== WebSocket.OPEN)
			setState('#rb-audio', 'PTT control connecting…', false);
		else if (!state.audioSocket || state.audioSocket.readyState !== WebSocket.OPEN)
			setState('#rb-audio', 'Audio path unavailable', false);
		else setState('#rb-audio', result || 'Audio path ready', !result || frames > 0);
	};
	let listenMeterTimer = 0;
	const updateListenMeter = buffer => {
		const meter = q('#rb-listen-meter');
		if (!meter || !(buffer instanceof ArrayBuffer) || buffer.byteLength < 2 || buffer.byteLength % 2 !== 0) return;
		const samples = new Int16Array(buffer);
		let sumSquares = 0;
		for (let i = 0; i < samples.length; i++) {
			const sample = samples[i] / 32768;
			sumSquares += sample * sample;
		}
		meter.value = Math.min(1, Math.sqrt(sumSquares / samples.length));
		if (listenMeterTimer) clearTimeout(listenMeterTimer);
		listenMeterTimer = window.setTimeout(() => {
			meter.value = 0;
			listenMeterTimer = 0;
		}, 250);
	};
	// The radio page calls play() with raw PCM before its playback GainNode; meter it without changing the audio.
	if (typeof window.play === 'function' && !window.play.rigbridgeMetered) {
		const playRadioAudio = window.play;
		const playWithLevelMeter = function(buffer) {
			updateListenMeter(buffer);
			return playRadioAudio.apply(this, arguments);
		};
		playWithLevelMeter.rigbridgeMetered = true;
		window.play = playWithLevelMeter;
	}
	const pttButton = () => q('#rb-ptt');
	const elapsedLabel = elapsedMs => {
		const seconds = Math.floor(Math.max(0, elapsedMs) / 1000);
		return String(Math.floor(seconds / 60)).padStart(2, '0') + ':' + String(seconds % 60).padStart(2, '0');
	};
	const updatePttTimer = () => {
		if (!state.keyed) return;
		const elapsedMs = performance.now() - keyedAt;
		const button = pttButton();
		if (button) button.textContent = 'Mic transmitting · ' + elapsedLabel(elapsedMs);
		pttTimer = window.setTimeout(updatePttTimer, 1000 - (elapsedMs % 1000));
	};
	const setKeyed = on => {
		state.keyed = on;
		if (pttTimer) {
			clearTimeout(pttTimer);
			pttTimer = 0;
		}
		if (on) {
			keyedAt = performance.now();
			updatePttTimer();
		} else {
			keyedAt = 0;
		}
		const button = pttButton();
		if (button) {
			button.classList.toggle('dn', on);
			button.setAttribute('aria-pressed', String(on));
			if (!on) button.textContent = 'Browser mic PTT · hold to talk';
		}
		if (on) setState('#rb-audio', 'Microphone transmitting', true);
		else setIdleStatus();
	};

	function connectSocket(field, path, delay = 1000) {
		const socket = new WebSocket(wsUrl(path));
		state[field] = socket;
		socket.onopen = () => {
			delay = 1000;
			if (!state.wanted) setIdleStatus();
		};
		socket.onclose = () => {
			release();
			setTimeout(() => connectSocket(field, path, Math.min(30000, delay * 2)), delay);
		};
	}

	function keyOn() {
		if (!state.wanted || !state.stream) return;
		if (!state.controller) { setState('#rb-audio', 'PTT unavailable · browser is read-only', false); return; }
		if (!state.radioConnected) { setState('#rb-audio', 'PTT unavailable · radio disconnected', false); return; }
		if (!state.pttSocket || state.pttSocket.readyState !== WebSocket.OPEN) {
			setState('#rb-audio', 'PTT control connecting…', false);
			return;
		}
		if (!state.audioSocket || state.audioSocket.readyState !== WebSocket.OPEN) {
			setState('#rb-audio', 'Audio path unavailable', false);
			return;
		}
		if (!state.keyed) {
			state.pttSocket.send('1');
			setKeyed(true);
			keyedAt = performance.now();
		}
	}

	function release() {
		if (state.wanted) result = state.keyed ? 'Last PTT: ' + frames + ' audio frames sent' : 'Released before microphone was ready';
		activePointerId = null;
		state.wanted = false;
		if (state.keyed && state.pttSocket?.readyState === WebSocket.OPEN) state.pttSocket.send('0');
		keyboardPtt = null;
		if (q('#rb-meter')) q('#rb-meter').value = 0;
		if (q('#rb-over')) q('#rb-over').hidden = true;
		setKeyed(false);
		stopCapture();
	}

	async function startCapture() {
		if (state.stream) { keyOn(); return; }
		if (!navigator.mediaDevices?.getUserMedia || !window.AudioWorkletNode) {
			result = 'This browser cannot capture microphone audio';
			setIdleStatus();
			state.wanted = false;
			return;
		}
		let context = null;
		let stage = 'audio context creation';
		try {
			context = new AudioContext({latencyHint: 'interactive'});
			state.context = context;
			const contextResume = context.resume().then(() => null, error => error);
			stage = 'microphone request';
			const streamRequest = navigator.mediaDevices.getUserMedia({audio: {
				channelCount: 1, echoCancellation: false, noiseSuppression: false, autoGainControl: false
			}});
			const stream = await streamRequest;
			if (!state.wanted || state.context !== context) {
				stream.getTracks().forEach(track => track.stop());
				return;
			}
			state.stream = stream;
			setState('#rb-audio', 'Microphone ready · preparing audio…', false);
			stream.getTracks().forEach(track => { track.onended = release; });
			stage = 'audio worklet setup';
			await context.audioWorklet.addModule('/rigbridge-audio-worklet.js');
			if (!state.wanted || state.context !== context) return;
			state.source = context.createMediaStreamSource(stream);
			state.gain = context.createGain();
			const range = q('#rb-gain');
			state.gain.gain.value = clamp(range?.value || 1, 0, 2);
			state.node = new AudioWorkletNode(context, 'rigbridge-pcm', {numberOfInputs: 1, numberOfOutputs: 1, outputChannelCount: [1]});
			state.node.port.onmessage = event => {
				if (state.context !== context) return;
				const {frame, peak} = event.data;
				const meter = q('#rb-meter');
				const over = q('#rb-over');
				if (meter) meter.value = Math.min(1, peak);
				if (over) over.hidden = peak < 0.99;

				if (state.wanted && state.keyed && state.audioSocket?.readyState === WebSocket.OPEN &&
					state.audioSocket.bufferedAmount <= 640) {
					state.audioSocket.send(frame.buffer);
					frames++;
				}
			};
			state.source.connect(state.gain).connect(state.node).connect(state.context.destination);
			setState('#rb-audio', 'Audio ready · starting PTT…', false);
			stage = 'audio activation';
			const resumeError = await contextResume;
			if (resumeError) throw resumeError;
			if (!state.wanted || state.context !== context) return;
			keyOn();
		} catch (error) {
			if (!context || state.context === context) {
				result = stage === 'microphone request' && error.name === 'NotAllowedError'
					? 'Microphone blocked. Check microphone access for this browser in system settings and for this site in the browser. ' + error.message
					: stage + ': ' + error.name + ' ' + error.message;
				setState('#rb-audio', result, false);
				state.wanted = false;
				stopCapture();
			}
		}
	}

	function stopCapture() {
		if (state.node) { state.node.port.onmessage = null; try { state.node.disconnect(); } catch (_) {} }
		if (state.source) { try { state.source.disconnect(); } catch (_) {} }
		if (state.stream) state.stream.getTracks().forEach(track => track.stop());
		if (state.context && state.context.state !== 'closed') state.context.close().catch(() => {});
		state.node = state.source = state.gain = state.stream = state.context = null;
	}

	function down(event) {
		if (event) { event.preventDefault(); event.stopPropagation(); }
		if (state.wanted) return;
		if (!state.controller || !state.radioConnected || document.hidden ||
			state.pttSocket?.readyState !== WebSocket.OPEN || state.audioSocket?.readyState !== WebSocket.OPEN) {
			setIdleStatus();
			return;
		}
		state.wanted = true;
		result = '';
		frames = 0;
		setState('#rb-audio', 'Starting microphone…', false);
		startCapture();
	}

	function bindPtt() {
		const button = pttButton();
		if (!button) return false;
		button.onpointerdown = event => {
			if (event.button !== undefined && event.button !== 0) return;
			if (activePointerId !== null || state.wanted || !event.isPrimary) return;
			activePointerId = event.pointerId;
			try { button.setPointerCapture?.(event.pointerId); } catch (_) {}
			down(event);
		};
		button.oncontextmenu = event => event.preventDefault();
		return true;
	}
	const endPointerPtt = event => {
		if (activePointerId === null || event.pointerId !== activePointerId) return;
		activePointerId = null;
		release();
	};
	document.addEventListener('pointerup', endPointerPtt, true);
	document.addEventListener('pointercancel', endPointerPtt, true);
	document.addEventListener('lostpointercapture', endPointerPtt, true);
	if (!bindPtt()) {
		const observer = new MutationObserver(() => { if (bindPtt()) observer.disconnect(); });
		observer.observe(document.documentElement, {childList: true, subtree: true});
	}

	const gainInput = q('#rb-gain');
	if (gainInput) {
		gainInput.value = clamp(cookieGet(cookieKey + '-mic-gain') ?? 1, 0, 2);
		q('#rb-gain-value').value = Number(gainInput.value).toFixed(2);
		gainInput.oninput = () => {
			const value = clamp(gainInput.value, 0, 2);
			if (state.gain) state.gain.gain.value = value;
			q('#rb-gain-value').value = value.toFixed(2);
			cookieSet(cookieKey + '-mic-gain', value);
		};
	}
	const speaker = q('#vol');
	if (speaker) {
		speaker.value = clamp(cookieGet(cookieKey + '-speaker-volume') ?? speaker.value, 0, 2);
		speaker.addEventListener('input', () => cookieSet(cookieKey + '-speaker-volume', clamp(speaker.value, 0, 2)));
	}

	function syncRadioKeys() {
		const ptt = pttButton();
		if (ptt) ptt.disabled = !state.controller || !state.radioConnected;
		const sideButtons = document.querySelectorAll('#side button');
		sideButtons.forEach(button => {
			if (button.id !== 'ls' && button !== ptt) button.disabled = !state.controller;
		});
		document.querySelectorAll('#keys button').forEach(button => button.disabled = !state.controller);
	}

	async function pollHealth() {
		const requestedAt = performance.now();
		const timeout = new AbortController();
		const timer = setTimeout(() => timeout.abort(), 3000);
		try {
			const response = await fetch('/healthz?token=' + encodeURIComponent(token), {cache: 'no-store', signal: timeout.signal});
			if (!response.ok) throw new Error('HTTP ' + response.status);
			const health = await response.json();
			if (!q('#name') && health.radio_control === 'connected') { location.reload(); return; }
			state.radioConnected = health.radio_control === 'connected' && health.radio_control_allowed;
			if (!health.controller && state.controller) release();
			state.controller = !!health.controller && !!health.radio_control_allowed;
			if (state.keyed && !health.ptt && requestedAt - keyedAt > 350) {
				release();
				result = 'Transmission stopped. Press PTT again.';
				frames = 0;
			}
			setState('#rb-radio', health.radio_control === 'connected' ?
				(health.radio_control_allowed ? 'Radio connected' : 'Radio connected · read-only') : 'Radio not connected',
				health.radio_control === 'connected');
			if (!state.radioConnected && state.wanted) release();
			syncRadioKeys();
			if (!state.wanted && !state.keyed) setIdleStatus();
		} catch (_) {
			state.radioConnected = false;
			if (state.wanted) release();
			syncRadioKeys();
			setIdleStatus();
			setState('#rb-radio', 'Bridge status unavailable', false);
		} finally {
			clearTimeout(timer);
			setTimeout(pollHealth, 500);
		}
	}

	connectSocket('pttSocket', '/ptt');
	connectSocket('audioSocket', '/audio');
	pollHealth();
	document.addEventListener('visibilitychange', () => { if (document.hidden) release(); });
	window.addEventListener('pagehide', release);
	window.addEventListener('blur', release);
	window.addEventListener('keydown', event => {
		const onButton = event.target === pttButton();
		if (event.key !== ' ' && !(onButton && event.key === 'Enter')) return;
		if (event.altKey || event.metaKey || event.ctrlKey || event.shiftKey) return;
		if (!onButton && event.target.closest('input,textarea,select,summary,button,.k,[contenteditable]')) return;
		event.preventDefault();
		event.stopImmediatePropagation();
		if (event.repeat || state.wanted || keyboardPtt !== null) return;
		keyboardPtt = event.key;
		down(event);
	}, true);
	window.addEventListener('keyup', event => {
		if (event.key !== keyboardPtt) return;
		event.preventDefault();
		event.stopImmediatePropagation();
		release();
	}, true);
})();
