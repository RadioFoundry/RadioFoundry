// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

class RigBridgePcmProcessor extends AudioWorkletProcessor {
	constructor() {
		super();
		this.samples = new Uint8Array(320);
		this.view = new DataView(this.samples.buffer);
		this.count = 0;
		this.step = sampleRate / 8000;
		this.bucketWeight = 0;
		this.bucketValue = 0;
		this.square = 0;
		this.peak = 0;
	}

	process(inputs, outputs) {
		const input = inputs[0] && inputs[0][0];
		const output = outputs[0] && outputs[0][0];
		if (output) output.fill(0);
		if (!input) return true;
		for (let i = 0; i < input.length; i++) {
			const sample = Math.max(-1, Math.min(1, input[i]));
			let remaining = 1;
			while (remaining > 0) {
				const weight = Math.min(remaining, this.step - this.bucketWeight);
				this.bucketValue += sample * weight;
				this.bucketWeight += weight;
				remaining -= weight;
				if (this.bucketWeight + 1e-9 >= this.step) {
					const value = Math.max(-1, Math.min(1, this.bucketValue / this.step));
					const pcm = value < 0 ? Math.round(value * 32768) : Math.round(value * 32767);
					this.view.setInt16(this.count * 2, pcm, true);
					this.count++;
					this.square += value * value;
					this.peak = Math.max(this.peak, Math.abs(value));
					this.bucketWeight = 0;
					this.bucketValue = 0;
					if (this.count === 160) {
						const frame = this.samples;
						const rms = Math.sqrt(this.square / 160);
						const peak = this.peak;
						this.samples = new Uint8Array(320);
						this.view = new DataView(this.samples.buffer);
						this.count = 0;
						this.square = 0;
						this.peak = 0;
						this.port.postMessage({frame, rms, peak}, [frame.buffer]);
					}
				}
			}
		}
		return true;
	}
}

registerProcessor('rigbridge-pcm', RigBridgePcmProcessor);
