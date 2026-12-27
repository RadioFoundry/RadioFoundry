// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Open25-DM32 Authors
// HR_C7000 PCM audio (audio_pcm.h): mic samples from the modem's PCM buffer, speaker samples to its prompt FIFO
// (docs/spec/hardware-dm32.md 9; modem-hrc7000.md 3, 8.1, 8.4).
//
// With AUDIO_CONTROL b4 set the modem fills 80 mic samples at 0x18000000 every 10 ms and raises PCM_wr (PIC 28). The
// mic interrupt paces everything: two halves make a 20 ms block, the task runs the block callback (never in the ISR)
// and queues the speaker block it returned. While the speaker is routed (AUDIO_CONTROL b7, set by the board's hook)
// a timer checks the prompt FIFO every 2 ms and pushes the queue 32 samples at a time while b31 says there is room. The
// CPU-fed speaker buffer (b5, 0x180000A0) sounded rough and choppy on the bench with every sample layout tried.
//
// The FIFO takes only two of those chunks (8 ms), less than a block, and the blocks come at the rate it plays them.
// Pushed as each block came, it was nearly empty at every block edge and ran dry there, which broke each tone up at
// 20 ms intervals (modem-hrc7000.md 8.4). So after the route turns on (or a gate edge) nothing is pushed until
// SPK_PRIME_BLOCKS are queued: the queue stays a block ahead of the FIFO, at the cost of one block of latency. A push
// that empties the queue mid-stream (a late or lost block) primes it again the same way. Each
// push is deferred until the FIFO has had room for HRC_PROMPT_SETTLE_US (prompt_fifo.h): written at once, a chunk could
// land in the half being played. The timer returns during that interval, so other interrupts can run.
//
// Sample format: mic buffer 16-bit native words; prompt FIFO 16-bit samples, low byte first (bench).
//
// The prompt FIFO also feeds the TX modulator (modem-hrc7000.md 8.4), so while the DMR engine or an air session (P25,
// NXDN, YSF) transmits (the gate, hrc_audio_pcm_tx_gate, from the DMR glue) ring play stays clear and nothing is
// pushed. Blocks queued meanwhile are dropped when it ends: a beep still running plays on from where it is, not from
// where it was cut. The boards set ring play through hrc_audio_pcm_ring, which applies the gate.
//
// Mic level for VOX (CONFIG_VOX, hrc_audio_pcm_mic_level): these radios have no analog mic level tap, so the level is
// measured on the same mic PCM. The first call turns the PCM interrupt on without the stream (the meter), and the
// interrupt turns it off again once nobody has asked for METER_IDLE_BLOCKS halves. The stream and the meter share
// AUDIO_CONTROL b4 and the interrupt: each turns them off only when the other isn't using them.
#include <string.h>
#include "config.h"
#include "audio_pcm.h"
#include "prompt_fifo.h"
#include "fm_rx_audio.h"

#if CONFIG_DMR	// the whole file: DMR only
#include "platform.h"
#include "dmr_glue.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/audio_job.h"
#include "app/rtos_static.h"
#if CONFIG_VOX
#include "audio/miclevel/miclevel.h"
#endif

#define AUDIO_TASK_PRIORITY	5	// above the radio task: a late block is an audible gap
#define AUDIO_TASK_STACK	1536	// words: the vocoder in the callback
#define HALF			C7_PCM_SAMPLES	// 80
#define SPK_BLOCKS		4	// two primed blocks, a third for decode jitter, one reserved for the producer
#define SPK_PRIME_BLOCKS	2	// queued before the first push after the queue was emptied (spk_drop) or ran out
#define SPK_POLL_US		2000u

static int16_t mic_blk[2][AUDIO_BLOCK_SAMPLES];	// double buffered: the ISR fills one while the task reads the other
static int16_t spk_q[SPK_BLOCKS][AUDIO_BLOCK_SAMPLES];
static volatile uint8_t spk_head, spk_tail;	// task writes head, ISR reads tail
static uint8_t spk_pos;			// samples of spk_q[spk_tail] already pushed
static volatile uint8_t mic_fill, mic_half;
static volatile int8_t mic_ready = -1;		// block index ready for the task

static hrc7000_t *modem;
static void (*speaker_pcm_cb)(bool on);
static TaskHandle_t task;
static audio_block_cb_t block_cb;
static void *block_ctx;
static volatile bool running;
static volatile bool spk_routed;		// the last speaker_pcm() state
static volatile bool fifo_held;	// another user (the board's AFSK) owns the FIFO: speaker PCM waits
static volatile uint16_t spk_gain = 32768u;	// Q15, hrc_audio_pcm_spk_gain
// underruns: pushes that emptied the queue while loud audio played and the FIFO still had room (it ran dry next)
static volatile uint32_t blocks, overruns, underruns;
static volatile uint32_t reprimes;	// the queue ran out mid-stream and its lead was rebuilt (since boot)
static volatile bool spk_primed;		// SPK_PRIME_BLOCKS were queued since the last spk_drop: the pushes go on
static bool spk_loud[SPK_BLOCKS];	// the queued block has a sample other than 0 (a beep, voice)
static volatile uint32_t loud_pushed;	// hrc_micros() when the last chunk of a loud block went to the FIFO
static volatile bool loud_recent;	// loud_pushed is set and less than FIFO_PLAY_MS old when last looked at
static volatile uint8_t spk_gen;	// bumped by spk_drop: a block the task filled meanwhile is not queued
// hrc_audio_pcm_on_sound: sound(false) after this many silent chunks (4 ms each) follow a loud one: the FIFO holds two
#define SOUND_END_CHUNKS	3u
static void (*sound_cb)(bool on);
static bool pushed_loud;		// a loud chunk went to the FIFO since the last sound(false)
static uint8_t quiet_chunks;		// silent chunks pushed since the last loud one
static volatile bool fifo_settling;	// a room observation is waiting for its write; lifecycle changes cancel it
static uint8_t fifo_gen;
static uint32_t fifo_ready_at, fifo_poll_at;	// timer context: earliest write, next space check
static volatile bool tx_gated;		// the DMR engine transmits: no ring play, no pushes
static bool ring_want;			// the board's ring play (hrc_audio_pcm_ring), applied when not gated
static bool ring_tones;			// APRS AFSK's tones play (hrc_audio_pcm_ring_tones): ring play on whatever ring_want
static uint32_t gate_at;		// hrc_micros() at the last close
// Gate closings; of those, with loud audio still queued or playing; checks that found ring play on while gated
static volatile uint32_t gates, loud_at_gate, ring_on_air;
static bool isr_registered;
#if HRC_FM_RX_HOST
// The FM input (hrc_audio_pcm_fm_input). The copy comes in 256-sample halves every 32 ms and the stream takes 160 every
// 20 ms, so a block waits until a half and a block are there: the reads then never catch up with the halves
#define FM_PRIME	(HRC7000_FM_RX_SAMPLES + AUDIO_BLOCK_SAMPLES)
static volatile bool fm_input;
static bool fm_primed;
static uint32_t fm_underruns;
#endif

#if CONFIG_VOX
#define METER_IDLE_BLOCKS	100u	// halves (1 s) without a mic_level() call: the meter stops
static miclevel_t meter;
static volatile bool meter_on;
static volatile uint8_t meter_idle;	// halves since the last mic_level() call
#endif

static volatile int16_t *const pcm_mic = (volatile int16_t *)C7_PCM_MIC_ADDR;

static void isr_pcm_wr(void)
{
	hrc7000_wr(modem, C7_INTERP_CLEAR, C7_INT_PCM_WR);
#if CONFIG_VOX
	if (meter_on) {
		miclevel_block(&meter, pcm_mic, HALF);
		if (++meter_idle >= METER_IDLE_BLOCKS) {
			meter_on = false;	// nobody reads it (VOX off): the stream's use alone decides now
			if (!running) {
				hrc7000_audio_bits(modem, 0, C7_AUDIO_PCM_MIC);
				hrc_irq_enable(IRQ_PCM_WR, false);
			}
		}
	}
#endif
	if (!running) {
		return;
	}
	int16_t *dst = &mic_blk[mic_fill][mic_half * HALF];
	for (uint32_t i = 0; i < HALF; i++) {
		dst[i] = pcm_mic[i];
	}
	if (++mic_half < 2) {
		return;
	}
	mic_half = 0;
	if (mic_ready >= 0) {
		overruns++;	// the task hasn't taken the previous block: it is overwritten
	}
	mic_ready = (int8_t)mic_fill;
	mic_fill ^= 1u;
	if (task != NULL) {
		BaseType_t woken = pdFALSE;
		vTaskNotifyGiveFromISR(task, &woken);
		portYIELD_FROM_ISR(woken);
	}
}

static void gate_check(void);

// Timer context: a space check and its deferred write are separate interrupts. The audio task may be decoding for
// longer than the FIFO's 8 ms capacity, but neither phase waits with all other interrupts masked.
static uint32_t fifo_feed(void)
{
	if (!spk_routed || fifo_held || tx_gated) {
		fifo_settling = false;
		return SPK_POLL_US;
	}
	if (fifo_settling && fifo_gen != spk_gen) {
		fifo_settling = false;
	}
	if (!spk_primed) {
		if ((uint8_t)((spk_head + SPK_BLOCKS - spk_tail) % SPK_BLOCKS) < SPK_PRIME_BLOCKS) {
			return SPK_POLL_US;
		}
		spk_primed = true;
	}
	if (spk_tail == spk_head) {
		fifo_settling = false;
		return SPK_POLL_US;
	}
	if (!fifo_settling) {
		if ((hrc7000_rd(modem, C7_AUDIO_CONTROL) & C7_AUDIO_RING_FULL) != 0) {
			return SPK_POLL_US;
		}
		uint32_t now = hrc_micros();	// after observing room: the full settling interval remains
		fifo_ready_at = now + HRC_PROMPT_SETTLE_US;
		fifo_poll_at = now + SPK_POLL_US;
		fifo_gen = spk_gen;
		fifo_settling = true;
		return HRC_PROMPT_SETTLE_US;
	}
	int32_t wait = (int32_t)(fifo_ready_at - hrc_micros());
	if (wait > 0) {
		return (uint32_t)wait;
	}
	fifo_settling = false;
	// Lifecycle changes cannot interleave with this non-nested interrupt. The raw push rechecks FIFO space and
	// writes at most one chunk; the next interrupt must make a fresh room observation before another write.
	if (!hrc7000_prompt_push(modem, &spk_q[spk_tail][spk_pos])) {
		return SPK_POLL_US;
	}
	if (spk_loud[spk_tail]) {
		loud_pushed = hrc_micros();
		loud_recent = true;
		quiet_chunks = 0;
		if (!pushed_loud) {
			pushed_loud = true;
			if (sound_cb != NULL) {
				sound_cb(true);
			}
		}
	} else if (pushed_loud && ++quiet_chunks >= SOUND_END_CHUNKS) {
		pushed_loud = false;
		if (sound_cb != NULL) {
			sound_cb(false);
		}
	}
	spk_pos = (uint8_t)(spk_pos + C7_PROMPT_CHUNK);
	if (spk_pos >= AUDIO_BLOCK_SAMPLES) {
		spk_pos = 0;
		spk_tail = (uint8_t)((spk_tail + 1u) % SPK_BLOCKS);
	}
	if (spk_tail == spk_head) {
		// This push emptied the queue: a block came late or was lost (an overrun). Pushing each block as it comes
		// from here on would leave the FIFO dry at every block edge for the rest of the stream, so the lead is
		// rebuilt first, one block of silence once instead of a gap every 20 ms. A stream on time never gets here
		if (loud_recent) {
			underruns++;	// once per run-out, not per poll
		}
		spk_primed = false;
		reprimes++;
	}
	wait = (int32_t)(fifo_poll_at - hrc_micros());
	return wait > 0 ? (uint32_t)wait : 1u;
}

static void fifo_tick(void)
{
	hrc_timer_stop(TIMER_PCM);	// one-shot timers stop and acknowledge at entry
	if (running) {
		hrc_timer_oneshot(TIMER_PCM, fifo_feed());
	}
}

#if HRC_FM_RX_HOST
static void fm_take(int16_t *pcm)
{
	if (!fm_primed && hrc_fm_rx_avail(HRC_FM_RX_STREAM) >= FM_PRIME) {
		fm_primed = true;
	}
	uint16_t n = fm_primed ? hrc_fm_rx_read_by(HRC_FM_RX_STREAM, pcm, AUDIO_BLOCK_SAMPLES) : 0u;
	if (n < AUDIO_BLOCK_SAMPLES) {
		memset(&pcm[n], 0, (AUDIO_BLOCK_SAMPLES - n) * sizeof *pcm);
		if (fm_primed) {
			fm_underruns++;
			fm_primed = false;
		}
	}
}

void hrc_audio_pcm_fm_input(bool on)
{
	fm_input = on;
}

uint32_t hrc_audio_pcm_fm_underruns(void)
{
	return fm_underruns;
}
#endif

static void audio_task(void *arg)
{
	(void)arg;
	static int16_t mic[AUDIO_BLOCK_SAMPLES];
	for (;;) {
		// Gated without the speaker stream only the gate's opening is waited for: 10 ms late is fine for the beep
		// after TX, and a hotspot keeps the gate closed for hours
		ulTaskNotifyTake(pdTRUE, tx_gated ? pdMS_TO_TICKS(10) : portMAX_DELAY);
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
		audio_job_service();
#endif
		gate_check();
		uint32_t s = hrc_irq_save();
		int8_t idx = mic_ready;
		if (idx >= 0) {
			memcpy(mic, mic_blk[idx], sizeof mic);
			mic_ready = -1;
		}
		hrc_irq_restore(s);
		audio_block_cb_t cb = block_cb;
		if (idx < 0 || !running || cb == NULL) {
			continue;
		}
#if HRC_FM_RX_HOST
		// The radio task stops the reader only after fm_input goes false, and never while this task, above it, runs
		if (fm_input) {
			fm_take(mic);
		} else {
			fm_primed = false;
		}
#endif
		uint8_t next = (uint8_t)((spk_head + 1u) % SPK_BLOCKS);
		// head is the reserved empty slot, even when the queue is full. The timer can free space during cb().
		int16_t *q = spk_q[spk_head];
		uint8_t gen = spk_gen;
		cb(mic, q, block_ctx);
		bool loud = false;
		uint32_t g = spk_gain;
		for (uint32_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			if (q[i] != 0) {
				loud = true;	// before the gain: a quiet beep still counts as sound for the gate
				if (g < 32768u) {
					q[i] = (int16_t)(((int32_t)q[i] * (int32_t)g) >> 15);
				}
			} else if (loud && g >= 32768u) {
				break;
			}
		}
		// A gate edge emptied the queue during cb(): this block is stale. Otherwise publish if space is ready now.
		s = hrc_irq_save();
		if (gen == spk_gen && next != spk_tail) {
			spk_loud[spk_head] = loud;
			spk_head = next;
		}
		hrc_irq_restore(s);
		blocks++;
	}
}

void hrc_audio_pcm_attach(hrc7000_t *m, void (*speaker_pcm)(bool on))
{
	modem = m;
	speaker_pcm_cb = speaker_pcm;
	// The meter's interrupt changes AUDIO_CONTROL b4 (isr_pcm_wr): from now on every shadow update, the board's FM
	// receive, transmit, idle and DMR entry included, runs with interrupts off
	hrc7000_set_crit(m, hrc_irq_save, hrc_irq_restore);
}

void hrc_audio_pcm_on_sound(void (*sound)(bool on))
{
	sound_cb = sound;
}

void hrc_audio_pcm_spk_gain(uint16_t q15)
{
	spk_gain = q15;
}

void hrc_audio_pcm_hold(bool on)
{
	uint32_t s = hrc_irq_save();
	if (fifo_held != on) {
		fifo_settling = false;	// another FIFO owner may write during even a brief hold
	}
	fifo_held = on;
	hrc_irq_restore(s);
}

// Empty the speaker queue and cancel its deferred write. Callers have interrupts off; the generation check also
// discards a block the audio task is filling just then.
static void spk_drop(void)
{
	spk_head = spk_tail = 0;
	spk_pos = 0;
	spk_primed = false;
	pushed_loud = false;
	spk_gen++;
	fifo_settling = false;
}

static void ring_apply(void)
{
	bool on = (ring_want || ring_tones) && !tx_gated;
	hrc7000_audio_bits(modem, on ? C7_AUDIO_RING_PLAY : 0, on ? 0 : C7_AUDIO_RING_PLAY);
}

// The board's ring play changes (a beep, APRS AFSK): the gate may be due to open first. The audio task, which opens it
// otherwise, starts with the first stream (a beep, voice): with none since boot, a DMR data or hotspot transmission
// left the gate closed, and APRS's tones off the modulator
void hrc_audio_pcm_ring(hrc7000_t *m, bool want)
{
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	modem = m;
	ring_want = want;
	gate_check();
	ring_apply();
	hrc_irq_restore(s);
}

void hrc_audio_pcm_ring_tones(hrc7000_t *m, bool on)
{
	uint32_t s = hrc_irq_save();
	modem = m;
	ring_tones = on;
	gate_check();
	ring_apply();
	hrc_irq_restore(s);
}

// Speaker audio queued or still in the FIFO: the FIFO has no empty flag, so a push is taken to play out within
// FIFO_PLAY_MS (an upper bound on its depth, a few 4 ms chunks)
#define FIFO_PLAY_MS	32u

bool hrc_audio_pcm_spk_pending(void)
{
	uint32_t s = hrc_irq_save();
	bool loud = false;
	for (uint8_t i = spk_tail; i != spk_head && !loud; i = (uint8_t)((i + 1u) % SPK_BLOCKS)) {
		loud = spk_loud[i];
	}
	if (loud_recent && hrc_micros() - loud_pushed >= FIFO_PLAY_MS * 1000u) {
		loud_recent = false;	// played out: an old time can't look recent again when the counter wraps
	}
	loud = loud || loud_recent;
	hrc_irq_restore(s);
	return loud;
}

// Closed by the DMR glue as the DMR engine or an air session starts to transmit; opened here once it has stopped
// (gate_check, from the audio task and every speaker_pcm call). GATE_MIN_US: the engine's TX start runs right after the
// close, and the gate must not open before it does
#define GATE_MIN_US	50000u

void hrc_audio_pcm_tx_gate(void)
{
	uint32_t s = hrc_irq_save();
	gate_at = hrc_micros();
	if (!tx_gated) {
		gates++;
		if (spk_routed && hrc_audio_pcm_spk_pending()) {
			loud_at_gate++;	// a beep was still sounding: its tail is cut, never sent
		}
		tx_gated = true;
		spk_drop();
		if (modem != NULL) {
			ring_apply();
		}
	}
	hrc_irq_restore(s);
	if (task != NULL) {
		xTaskNotifyGive(task);	// to open it again once the engine is done
	}
}

// Interrupts on or off. All of it under the lock: a close from another task between a check and the opening (a new
// tx_begin moves gate_at) must leave the gate closed
static void gate_check(void)
{
	if (!tx_gated || modem == NULL) {
		return;
	}
	uint32_t s = hrc_irq_save();
	if ((modem->audio_ctl & C7_AUDIO_RING_PLAY) != 0) {
		ring_on_air++;	// never: ring play came on while gated
	}
	if (tx_gated && hrc_micros() - gate_at >= GATE_MIN_US && !hrc_dmr_tx_active()) {
		tx_gated = false;
		spk_drop();	// what was queued meanwhile is stale
		ring_apply();
	}
	hrc_irq_restore(s);
}

bool hrc_audio_pcm_speaker_blocked(void)
{
	gate_check();	// the task opens it only every few ms: ask now
	return tx_gated;
}

void hrc_audio_pcm_gate_stats(uint32_t *closings, uint32_t *late, uint32_t *ring_on)
{
	*closings = gates;
	*late = loud_at_gate;
	*ring_on = ring_on_air;
}

void hrc_audio_pcm_gate_reset(void)
{
	gates = loud_at_gate = ring_on_air = 0;
	underruns = 0;	// on the same line
}

// Once: registering masks the source, so never while the meter or the stream has it on
static void isr_register(void)
{
	uint32_t s = hrc_irq_save();	// the stream (audio users' task) and the meter (radio task) can both get here first
	if (!isr_registered) {
		hrc_irq_register(IRQ_PCM_WR, isr_pcm_wr);
		hrc_irq_register(IRQ_TIMER6, fifo_tick);
		hrc_irq_enable(IRQ_TIMER6, true);
		isr_registered = true;
	}
	hrc_irq_restore(s);
}

// The one place that creates the task, while its handle is NULL: its memory is static (app/rtos_static.h)
static void create_audio_task(void)
{
	RTOS_TASK(audio_task, "audio", AUDIO_TASK_STACK, NULL, AUDIO_TASK_PRIORITY, &task);
}

#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
bool hrc_audio_pcm_defer(void (*job)(void))
{
	if (task == NULL) {
		create_audio_task();
	}
	return audio_job_submit(task, job);
}
#endif

// Boards attach the modem before the first beep, RF chips found or not. Should one attach late or never, a beep (the TX
// deny tone, a key tone) would fault on the NULL modem: start refuses and stop does nothing instead
bool hrc_audio_pcm_start(audio_block_cb_t cb, void *ctx)
{
	if (modem == NULL) {
		return false;
	}
	if (task == NULL) {
		isr_register();
		create_audio_task();
	}
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	else if (!isr_registered) {
		isr_register();
	}
#endif
	uint32_t irq = hrc_irq_save();
	block_ctx = ctx;
	block_cb = cb;
	mic_fill = 0;
	mic_half = 0;
	mic_ready = -1;
	spk_drop();
	hrc_barrier();
	running = true;
	hrc7000_wr(modem, C7_INTERP_CLEAR, C7_INT_PCM_WR);
	hrc_irq_enable(IRQ_PCM_WR, true);
	hrc7000_audio_bits(modem, C7_AUDIO_PCM_MIC, 0);	// under the lock set at attach
	hrc_timer_oneshot(TIMER_PCM, SPK_POLL_US);
	hrc_irq_restore(irq);
	return true;
}

// Stop callbacks and FIFO refills without draining queued speaker PCM. The caller releases the speaker route;
// the next start drops any remaining queue contents.
void hrc_audio_pcm_stop(void)
{
	if (modem == NULL) {
		return;
	}
	uint32_t s = hrc_irq_save();	// the meter's interrupt decides on the same state
	running = false;
	fifo_settling = false;
	hrc_timer_stop(TIMER_PCM);
	block_cb = NULL;
#if CONFIG_VOX
	bool keep = meter_on;
#else
	bool keep = false;
#endif
	if (!keep) {
		hrc7000_audio_bits(modem, 0, C7_AUDIO_PCM_MIC);
		hrc_irq_enable(IRQ_PCM_WR, false);
	}
	hrc_irq_restore(s);
}

// Speaker PCM: the modem plays the CPU's samples instead of its FM demodulator (the board's hook owns the bits).
// Callers repeat the call every block (beep.c), from inside the block callback, so the queue starts empty only when
// the route turns on: emptying it on every call threw away the block being queued and the one playing (choppy beeps)
void hrc_audio_pcm_speaker(bool on)
{
	uint32_t irq = hrc_irq_save();
	if (on != spk_routed) {
		spk_drop();
	}
	spk_routed = on;
	hrc_irq_restore(irq);
	if (speaker_pcm_cb != NULL) {
		speaker_pcm_cb(on);
	}
	gate_check();
}

const hal_audio_t hrc_audio_pcm = { HRC_AUDIO_PCM_OPS };

void hrc_audio_pcm_stats(uint32_t *b, uint32_t *ov, uint32_t *un)
{
	*b = blocks;
	*ov = overruns;
	*un = underruns;
}

uint32_t hrc_audio_pcm_spk_reprimes(void)
{
	return reprimes;
}

void hrc_audio_pcm_reset_stats(void)
{
	blocks = overruns = underruns = 0;
}

#if CONFIG_VOX
// hal_power_t.mic_level. Task level (the radio task's VOX poll, the debug link). The first call after the meter
// stopped turns it on and returns 0: the level needs a block
uint8_t hrc_audio_pcm_mic_level(void)
{
	if (modem == NULL) {
		return 0;
	}
	meter_idle = 0;
	if (meter_on) {
		return meter.level;
	}
	isr_register();
	uint32_t s = hrc_irq_save();
	miclevel_reset(&meter);
	meter_idle = 0;
	meter_on = true;
	if (!running) {
		hrc7000_wr(modem, C7_INTERP_CLEAR, C7_INT_PCM_WR);	// a stale flag would count as a block at once
	}
	hrc_irq_enable(IRQ_PCM_WR, true);
	hrc7000_audio_bits(modem, C7_AUDIO_PCM_MIC, 0);
	hrc_irq_restore(s);
	return 0;
}

void hrc_audio_pcm_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on)
{
	*level = meter.level;
	*peak = meter.peak;
	*halves = meter.blocks;
	*on = meter_on;
}
#endif

#endif	// CONFIG_DMR
