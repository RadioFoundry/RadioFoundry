// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The host link: one task that owns the board's host port (board.host_port: USB CDC-ACM on the STM32 radios, the
// programming cable's UART on others) and hands its byte stream to one protocol at a time:
//
//   idle      nothing going on; the next request picks the protocol
//   hotspot   a request starting 0xE0 (an MMDVM frame) when the hotspot is allowed starts a trial (line noise on a
//             UART, a loose cable, is full of 0xE0): the radio becomes an MMDVM modem only after two host-like
//             frames in a row (mmdvm_trial_begin). A frame that isn't host-like, a byte the framer throws away, or
//             HOSTLINK_HOTSPOT_OPEN_MS without the second frame ends the trial quietly (counted in
//             hostlink_hotspot_noise). hostlink_mode() reports idle during the trial. After it, the radio is the MMDVM
//             modem (core/hotspot) and takes the DMR modem from the call stack (through the radio core's
//             hotspot_radio_ops_t). It leaves after HOSTLINK_HOTSPOT_IDLE_MS without a frame, unless the host is one
//             that sends nothing between calls (mmdvm_host_quiet: no time limit), when the port closes
//             (the port's connected() going from true to false: a POSIX host closing it drops DTR, or USB unmounted
//             while open), or when the UI asks (hostlink_hotspot_exit). Never because DTR is clear: MMDVMHost on
//             Windows opens the port with DTR cleared (docs/spec/mmdvm-protocol.md 5.1)
//   tnc       a request starting with a byte the TNC protocol claims (KISS 0xC0, NMEA '$'; core/aprs/aprs_host.c):
//             its bytes go to it; back to idle after HOSTLINK_TNC_IDLE_MS without one. Its output (received
//             packets, iGate lines) also goes out in idle mode when it has some (the user turned KISS on). With
//             CONFIG_USRP_SERIAL the TNC slot holds core/usbaudio/usrp_serial.c, which passes the bytes on to KISS
//             and takes the frames that are USRP datagrams (0xC0 then "USRP"; docs/spec/usb-audio.md 9.3)
//   cps       anything else goes to the CPS handler, when one is registered (docs/spec/open-firmware-cps.md); back
//             to idle after HOSTLINK_CPS_IDLE_MS without a CPS byte (side protocol frames don't count)
//
// A side protocol (the debug link, docs/spec/debuglink.md) may be registered beside these: its frames start with a
// byte no other protocol starts a request with (0xA5; MMDVM is 0xE0, CPS requests are ASCII letters). It never
// changes the mode. Its first byte is recognized at a request boundary: in idle mode always, in a CPS session
// whenever the engine holds no part of a request, or after the CPS_GAP_MS quiet that starts a new request or right
// after another side frame, in hotspot mode only between MMDVM frames (where the MMDVM
// framer would throw the byte away as junk). Once a side frame has started, its bytes go to it until it ends or
// times out.
//
// PPP (CONFIG_NET_PPP, docs/spec/ppp.md 4) is a personality of a serial port, as the network adapter is of the USB
// one: in idle mode a request starting with the PPP flag 0x7E (pppd's first LCP frame), or the debug link's PPP op,
// gives the port to PPP (core/net/ppp.c). The network personality is then in use: the IP gateway and its services,
// and the protocols above over UDP serial, with their modes as on the adapter. The port is the protocols' again when
// the PPP link ends: LCP Terminate either way, negotiation timed out, 60 s without a frame from the peer, or a frame
// starting with another protocol's first byte (those bytes then go to that protocol at once).
#ifndef RFOUNDRY_HOSTLINK_H
#define RFOUNDRY_HOSTLINK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"

#define HOSTLINK_HOTSPOT_IDLE_MS	20000	// a standard host polls GET_STATUS every 250 ms; 20 s of nothing = gone.
						// Not for a host that doesn't poll (mmdvm_host_quiet)
#define HOSTLINK_HOTSPOT_OPEN_MS	500	// the trial's two frames come this soon after its 0xE0 (a host sends its
						// next command about 10 ms after the reply), else it was noise
#define HOSTLINK_HOTSPOT_GONE_MS	1000	// the port away this long: unplugged. A bus reset or a short suspend isn't
#define HOSTLINK_CPS_IDLE_MS		10000
#define HOSTLINK_TNC_IDLE_MS		30000

typedef enum { HOSTLINK_IDLE, HOSTLINK_HOTSPOT, HOSTLINK_CPS, HOSTLINK_TNC } hostlink_mode_t;

// Start the task (after the settings are loaded: the USB personality depends on them). With settings_t.usb_mode 1
// (CONFIG_USB_NETWORK) the radio comes up as the network adapter; a host that doesn't configure it within 10 s of
// enumerating it gets the serial port back for this boot (docs/spec/usb-network.md 1)
void hostlink_start(void);
// The USB network settings changed in the settings store (usb_mode, net_flags, net_link_ip): apply what applies at
// run time (control station passthrough, the link addressing). usb_mode takes effect at the next power-on
void hostlink_settings_changed(void);

hostlink_mode_t hostlink_mode(void);
uint32_t hostlink_hotspot_noise(void);	// 0xE0 starts that never opened a session (line noise)

// The hotspot may be entered from the host (a setting; default allowed). Turning it off leaves hotspot mode
void hostlink_set_hotspot_allowed(bool allowed);
// Leave hotspot mode now (the UI's exit); the host must send a request again to come back
void hostlink_hotspot_exit(void);
// Switch the USB personality to the network adapter (true) or the serial port, after the current request's reply has
// gone out (the host link task does it between passes). False if the board has no network personality
bool hostlink_request_usb_network(bool network);
// The network personality is the one in use (UDP serial, the IP gateway): the USB adapter, or a PPP link
bool hostlink_network_mode(void);
#if CONFIG_NET_PPP
// Start PPP on the serial host port (true; our LCP Configure-Request goes out at once) or end it (false: LCP
// Terminate), after the current request's reply has gone out
void hostlink_request_ppp(bool on);
#endif

// The CPS protocol, when it exists: called from the host link task with each chunk of bytes in a CPS session
// (requests are not framed here; the handler splits them, e.g. by the 3 ms gap), and with len 0 (buf NULL) as a tick
// on every pass of the task while the session lasts. Replies go out with hostlink_write. mid_request (may be NULL) says
// the handler holds part of a request: then a quiet gap is no request boundary, and the rest stays the handler's.
// request_start (may be NULL) says a byte can start a request: on an idle port any other byte, or that byte away from
// a request boundary, is line noise, dropped without opening a session. answered (may be NULL) counts the requests
// answered since boot: a session that answered none was opened by noise
typedef void (*hostlink_cps_fn)(const uint8_t *buf, size_t len, uint32_t now_ms);
void hostlink_set_cps_handler(hostlink_cps_fn fn, bool (*mid_request)(void), bool (*request_start)(uint8_t b),
			      uint32_t (*answered)(void));
// The side protocol: start is the first byte of its frames; feed takes bytes that start (buf[0] == start) or continue
// a frame and returns how many it took (0: not its own after all, the bytes go to the other protocols); in_frame
// says whether a frame is in progress (its next bytes belong to it). Called from the host link task; replies go out
// with hostlink_write. Must not block for long: the hotspot's GET_STATUS answers wait meanwhile
typedef struct {
	uint8_t start;
	size_t (*feed)(const uint8_t *buf, size_t len, uint32_t now_ms);
	bool (*in_frame)(uint32_t now_ms);
} hostlink_side_t;
void hostlink_set_side_protocol(const hostlink_side_t *side);
// The TNC protocol (KISS for APRS): claims says whether a request starting with byte b is its own (checked in idle
// mode at a request boundary, and with CONFIG_USRP_SERIAL in CPS mode too: hostlink_tnc_takes); feed takes its
// bytes; in_frame says a frame is in progress (side protocol frames wait); output copies bytes it has for the host
// (idle and TNC modes, every pass), 0 when none. Host link task only
typedef struct {
	bool (*claims)(uint8_t b);
	void (*feed)(const uint8_t *buf, size_t len, uint32_t now_ms);
	bool (*in_frame)(void);
	size_t (*output)(uint8_t *buf, size_t max);
} hostlink_tnc_t;
void hostlink_set_tnc(const hostlink_tnc_t *tnc);
#if CONFIG_USRP_SERIAL
// The TNC registered so far, NULL if none (usrp_serial.c wraps it)
const hostlink_tnc_t *hostlink_tnc(void);
#endif
#if CONFIG_USRP_SERIAL
// A chunk of the main protocols goes straight to the TNC slot (usrp_serial.c, hostlink_policy.c), ahead of the
// hotspot's 0xE0 and the CPS handler: while a USRP host holds the port (holds: all its bytes, wherever a chunk starts),
// in TNC mode inside a 0xC0 frame whose bytes still come (in_frame: usrp_serial_in_frame, a 0xE0 there is data), and
// for a 0xC0 the TNC claims starting a new request in CPS mode (no CPS request starts with it). While a host is served,
// its stream split by the line's timing so never reaches the CPS handler, which writes flash on some binary requests,
// nor starts a hotspot trial. Before that, a frame split by a pause of USRP_SERIAL_GAP_MS or more is cut there.
// side_held (LINK_HOLD, debuglink.md 3.31) stops only that last case, the one that would open the TNC
bool hostlink_tnc_takes(hostlink_mode_t mode, bool new_request, uint8_t b, bool holds, bool in_frame, bool claims,
			bool side_held);
#endif
// Bytes to the host; only from the host link task (the CPS handler, the hotspot, the side protocol)
size_t hostlink_write(const uint8_t *buf, size_t len);
// The same to the serial port the current request came from, never UDP serial (PPP's own frames)
size_t hostlink_port_write(const uint8_t *buf, size_t len);
// The current request came from another port than board.host_port (the Bluetooth module's serial link,
// CONFIG_BT_HOSTLINK; docs/spec/bluetooth.md 6): what only a cable may do is refused
bool hostlink_remote(void);
#if CONFIG_BT_HOSTLINK
// Bytes the port not active dropped while a protocol held the active one
uint32_t hostlink_port_drops(void);
#endif

// Bytes an idle port dropped as line noise since boot, for the debug link
uint32_t hostlink_noise_bytes(void);

// A side protocol client may hold the port (opt-in, DL_CMD_LINK_HOLD): while it does, nothing moves an idle port to
// another protocol, so a disturbed line can't take the port from under it, and its frames end a CPS session that never
// answered a request. Ends when released or after HOSTLINK_SIDE_HOLD_MS without a valid frame (a client that went away)
#define HOSTLINK_SIDE_HOLD_MS		60000
void hostlink_side_hold(bool on, uint32_t now_ms);
// The side protocol took a valid frame
void hostlink_side_frame(uint32_t now_ms);
// For the link watch's record: the mode in bits 24-31, seconds since the port last gave a byte in bits 16-23 (255: that
// long or more, or never)
uint32_t hostlink_port_state(uint32_t now_ms);

// Whether a frame's length and command bytes can be what opens an MMDVM session (hostlink_policy.c): a stray 0xE0 on a
// disturbed line must not switch the port to hotspot mode
bool hostlink_mmdvm_first_frame(uint8_t len, uint8_t cmd);
// Whether the byte after a first KISS FEND can be a KISS frame's: another FEND, or a command on port 0
bool hostlink_kiss_second(uint8_t b);
// The same for the TNC slot's first frame: also a USRP datagram's 'U' where CONFIG_USRP_SERIAL is on (usb-audio.md 9.3)
#if CONFIG_USRP_SERIAL
bool hostlink_tnc_second(uint8_t b);
#else
#define hostlink_tnc_second(b) hostlink_kiss_second(b)
#endif

// The MMDVM probe on a UART host port (hostlink_policy.c): a short low pulse reads as 0xE0, so an idle port holds a
// 0xE0's first bytes until the length and command are in (across chunks) and changes mode only for a plausible frame.
// Held bytes older than HOSTLINK_PROBE_MS were noise (a frame's first bytes come together)
#define HOSTLINK_PROBE_LEN		3	// start, length and command
#define HOSTLINK_PROBE_MS		20
typedef struct {
	uint32_t start_ms;
	uint8_t b[HOSTLINK_PROBE_LEN];
	uint8_t n;
} hostlink_probe_t;
typedef enum {
	HOSTLINK_PROBE_NONE,	// buf is not part of a possible frame: nothing taken
	HOSTLINK_PROBE_HELD,	// bytes taken and held, the frame not decided yet
	HOSTLINK_PROBE_FRAME,	// b holds a plausible frame's first HOSTLINK_PROBE_LEN bytes
	HOSTLINK_PROBE_NOISE,	// the 0xE0 was noise: b[1..] are the bytes after it, a new request each (a CPS request
				// that started within HOSTLINK_PROBE_MS of the pulse)
} hostlink_probe_verdict_t;
// side_start: the side protocol's start byte (a side frame after a held 0xE0 ends the probe), or -1. *taken: the bytes
// of buf used; *noise: dropped bytes are added
hostlink_probe_verdict_t hostlink_probe_feed(hostlink_probe_t *p, const uint8_t *buf, size_t len, uint32_t now_ms,
					     bool new_request, int side_start, size_t *taken, uint32_t *noise);

// The side protocol's hold (hostlink_policy.c)
typedef struct {
	bool held;
	uint32_t last_ms;
} hostlink_side_hold_t;
void hostlink_side_hold_set(hostlink_side_hold_t *h, bool on, uint32_t now_ms);
void hostlink_side_hold_frame(hostlink_side_hold_t *h, uint32_t now_ms);
bool hostlink_side_hold_active(hostlink_side_hold_t *h, uint32_t now_ms);

// When to leave hotspot mode (hostlink_policy.c, no RTOS: the host tests run it). Fed after every pass of the task
typedef enum {
	HOSTLINK_STAY,
	HOSTLINK_LEAVE_USER,		// hostlink_hotspot_exit, or the hotspot was disallowed
	HOSTLINK_LEAVE_CLOSED,		// connected() went from true to false (port closed, DTR dropped, USB unmounted)
	HOSTLINK_LEAVE_GONE,		// the port isn't there any more (unplugged, suspended), whatever DTR said
	HOSTLINK_LEAVE_IDLE,		// no frame for HOSTLINK_HOTSPOT_IDLE_MS from a host that polls
} hostlink_leave_t;

typedef struct {
	bool was_connected;
	bool absent;			// the port isn't there, since absent_ms of the host's silence
	uint32_t absent_ms;
} hostlink_session_t;

// Why hotspot mode was last left (HOSTLINK_STAY = not left yet since boot), for the debug link
hostlink_leave_t hostlink_last_leave(void);

// On entering hotspot mode, with the port's connected() at that moment
void hostlink_session_start(hostlink_session_t *s, bool connected);
// connected: the port's connected() now (DTR); present: the port exists (USB configured and not suspended; true when
// the port can't tell); idle_ms: since the last MMDVM frame; quiet: the host sends nothing between calls, so only the
// port or the user ends the session
hostlink_leave_t hostlink_session_check(hostlink_session_t *s, bool connected, bool present, bool exit_requested,
				       uint32_t idle_ms, bool quiet);
// A trial begun by a 0xE0 (see the top of this file) failed: still in it (open = !mmdvm_in_trial()) and mmdvm dropped a
// frame as noise, the framer threw bytes away (junk), or HOSTLINK_HOTSPOT_OPEN_MS passed since the 0xE0
bool hostlink_trial_failed(bool open, bool dropped, bool junk, uint32_t since_entry_ms);

#endif
