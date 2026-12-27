// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Minimal IPv4 gateway between a USB network link and DMR packet data
 */

#ifndef RFOUNDRY_IPGATEWAY_H
#define RFOUNDRY_IPGATEWAY_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"	// USRP_ADPCM: ipGatewayStats_t's layout

// Addressing, chosen at compile time, as TS 102 361-3 5.1.1 has it: a radio network for the radios, and a peripheral
// network for the host behind each radio. Each range is a base address and a prefix length of 8 to 24 bits, and maps
// the low bits of the address to a DMR ID. Bigger IDs are truncated: in a /16 radio 0x010203 is x.y.2.3, and its host
// also gets the data sent to radio 0x0203. Sending from the host to x.y.2.3 reaches 0x0203 only.
//   individual   12.0.0.0/8 (default)  the radio network, DMR IDs. The radio itself is its own ID's address: radio
//                                      10005 is 12.0.39.21 (or 10.250.39.21 with 10.250.0.0/16). Over the air the
//                                      packets keep the CAI addresses (12.x.y.z, 13.x.y.z, 225.x.y.z), see
//                                      dmrData.c
//   peripheral   the next range        the radios' peripheral networks: the host behind each radio, by its DMR ID.
//                (13.0.0.0/8)          The host gets its own radio's by DHCP: 13.0.39.21 for radio 10005 (10.251.39.21
//                                      with 10.250.0.0/16). On the air its packets carry 13.x.y.z, address ID 1 in the
//                                      compressed header (dmrData.h), and packets to 13.<our ID> come to the host
//   multicast    225.0.0.0/8           talkgroups, both ways: send to 225.x.y.z for talkgroup x.y.z, and group data
//                                      received over the air arrives there (join the group on the radio's interface)
//   link         /32 (default)         the host alone: the host is 13.<ID>/32, the radio 12.<ID>, and option 121 has a
//                                      route to the radio on the link (router 0.0.0.0) and routes the individual,
//                                      peripheral, multicast (and group) ranges through the radio. Each radio has
//                                      addresses of its own, so several radios can be plugged into one host. The
//                                      radio answers ARP for every address but the host's, in case the host ignores
//                                      the on link route.
//                or /1 to the individual prefix less 1, holding the individual and peripheral ranges (e.g.
//                                      IPGW_LINK_PREFIX 7: 12.0.0.0/7), for hosts that can't use a /32 with a route on
//                                      the link: the same addresses, the host 13.<ID>/7, every radio and every radio's
//                                      host on the link (the radio answers ARP for all but the host). One radio per
//                                      host. Option 121 routes the multicast range (and the group range when it is
//                                      off the link).
//   group        none (optional)       a unicast range for sending to talkgroups, for hosts or apps that can't use the
//                                      multicast route, e.g. 10.252.0.0/16 next to 10.250.0.0/16.
//                                      Define IPGW_GROUP_NET and IPGW_GROUP_PREFIX to have it.
//   off-net      none (run time)       any other unicast address, through a gateway radio's DMR ID when one is set
//                                      (ipGatewaySetOffNetId); dropped without one
// Everything to the radio's own address is the radio's: ping, DHCP, IPGW_SERIAL_PORT, TCP (ipGatewaySetTCP) and the
// UDP ports its services bind (ipGatewayUdpBind). UDP to another port gets an ICMP port unreachable, SCTP an ICMP
// protocol unreachable; nothing to it goes over the air.
// The top individual address (12.255.255.255) is the all call (16777215), for the DMR application ports 4000-4099
// only; as are 255.255.255.255 and, on a shared link, the subnet broadcast. Received all calls and monitor records go
// to the host's broadcast address: the subnet broadcast on a shared link, 255.255.255.255 on a /32. The one below it is
// IPGW_ANY_RADIO_IP. Both are in the all unit range (FFFFF0-FFFFFF, TS 102 361-1 Annex A): no radio has them.
#ifndef IPGW_INDIVIDUAL_NET
#define IPGW_INDIVIDUAL_NET		0x0C000000u		// 12.0.0.0
#define IPGW_INDIVIDUAL_PREFIX	8
#endif
#ifndef IPGW_MULTICAST_NET
#define IPGW_MULTICAST_NET		0xE1000000u		// 225.0.0.0
#define IPGW_MULTICAST_PREFIX	8
#endif
#ifndef IPGW_PERIPHERAL_NET
#define IPGW_PERIPHERAL_NET		(IPGW_INDIVIDUAL_NET + (1u << (32 - IPGW_INDIVIDUAL_PREFIX)))	// the next range: 13.0.0.0
#endif
#define IPGW_PERIPHERAL_PREFIX	IPGW_INDIVIDUAL_PREFIX
#ifndef IPGW_LINK_PREFIX
#define IPGW_LINK_PREFIX		32
#endif

#define IPGW_MASK(prefix)		(0xFFFFFFFFu << (32 - (prefix)))
#define IPGW_NETMASK			IPGW_MASK(IPGW_LINK_PREFIX)
#define IPGW_POINT_TO_POINT		(IPGW_LINK_PREFIX == 32)
#define IPGW_ALL_CALL_IP		(IPGW_INDIVIDUAL_NET | ~IPGW_MASK(IPGW_INDIVIDUAL_PREFIX))
// The radio on this link, whatever its DMR ID or link addressing: TCP to it is the radio's own (the host routes the
// individual range through the radio, DHCP option 121), so a host that can't know the radio's address or resolve its
// mDNS name reaches its services (a web page: docs/spec/usb-network.md 1). Ping is answered; UDP and SCTP get an ICMP
// error. Never over the air: no DMR ID is it
#define IPGW_ANY_RADIO_IP		(IPGW_ALL_CALL_IP - 1)
#if IPGW_POINT_TO_POINT
#define IPGW_BROADCAST_IP		0xFFFFFFFFu
#else
#define IPGW_BROADCAST_IP		((IPGW_INDIVIDUAL_NET & IPGW_NETMASK) | ~IPGW_NETMASK)
#endif
#define IPGW_ALL_CALL_ID		0x00FFFFFFu

_Static_assert((IPGW_INDIVIDUAL_PREFIX >= 8) && (IPGW_INDIVIDUAL_PREFIX <= 24) &&
				(IPGW_MULTICAST_PREFIX >= 8) && (IPGW_MULTICAST_PREFIX <= 24), "address ranges must be /8 to /24");
#if defined(IPGW_GROUP_NET)
_Static_assert((IPGW_GROUP_PREFIX >= 8) && (IPGW_GROUP_PREFIX <= 24), "address ranges must be /8 to /24");
#endif
_Static_assert((IPGW_LINK_PREFIX == 32) || ((IPGW_LINK_PREFIX >= 1) && (IPGW_LINK_PREFIX < IPGW_INDIVIDUAL_PREFIX) &&
				((IPGW_PERIPHERAL_NET & IPGW_NETMASK) == (IPGW_INDIVIDUAL_NET & IPGW_NETMASK))),
				"the link must be a /32 or hold the individual and peripheral ranges");
_Static_assert((IPGW_MULTICAST_NET >> 28) == 0xE, "the multicast range must be in 224.0.0.0/4");
// The peripheral range follows the individual range: it must be unicast and not another range of the gateway's
_Static_assert((IPGW_PERIPHERAL_NET > IPGW_INDIVIDUAL_NET) && ((IPGW_PERIPHERAL_NET >> 28) < 0xE),
				"the peripheral range must be unicast, after the individual range");
#if defined(IPGW_GROUP_NET)
_Static_assert(((IPGW_GROUP_NET & IPGW_MASK(IPGW_PERIPHERAL_PREFIX)) != IPGW_PERIPHERAL_NET) &&
				((IPGW_PERIPHERAL_NET & IPGW_MASK(IPGW_GROUP_PREFIX)) != IPGW_GROUP_NET),
				"the group range must not overlap the peripheral range (the one after the individual range)");
#endif

// Every data burst received over the air also goes to the host, as a UDP broadcast from the radio to this port:
// version (1), timeslot (1-2), color code, DT, flags (dmrBurst_t), length, payload.
#define IPGW_MONITOR_PORT	40077

// UDP to the radio itself on this port carries the radio's serial protocol, so that MMDVMHost (Modem Protocol=udp,
// ModemAddress = ipGatewayRadioIP(), ModemPort = 3334) and the CPS style 'D' commands also work without a serial port
#define IPGW_SERIAL_PORT	3334

// Raw DMR data, without the IP and UDP headers (28 bytes, about 2½ Rate 1/2 blocks, less air time). A UDP datagram from
// the host to any radio ID's or talkgroup's address on this port goes over the air as just its payload: the user data
// of an unconfirmed Rate 1/2 packet with SAP 10 (short data). Unconfirmed or confirmed packets
// received over the air that aren't IP based (any SAP but 3 and 4) come to the host the same way, as the payload of a
// datagram from the sender's address to the host's (or the talkgroup's multicast address), both ports this one. The all
// call works here too.
#define IPGW_RAW_PORT		40078

#define IPGW_MAX_FRAME		600				// largest Ethernet frame handled, bigger datagrams can't go over the air anyway

// MTUs (docs/spec/usb-network.md 3.2). The link's: the IP packets the gateway's frames hold, what DHCP gives the host
// (option 26). The air's (IPGW_AIR_MTU): what one transmission takes, DMR_DATA_IP_MTU, which is not below the link's,
// so on the radio every host packet fits. A host packet for the air that doesn't is dropped and counted; with DF set the
// host gets an ICMP "fragmentation needed" with the air MTU as the next-hop MTU (RFC 1191), so path MTU discovery
// finds it. The host tests build a narrower air (ipGatewayTestAir440) to run that path
#define IPGW_LINK_MTU		(IPGW_MAX_FRAME - 14)
#ifndef IPGW_AIR_MTU
#define IPGW_AIR_MTU		DMR_DATA_IP_MTU
#endif
typedef struct
{
	uint32_t airTooBig;						// host packets for the air that don't fit one transmission (dropped)
	uint32_t fragNeeded;					// ICMP "fragmentation needed" sent back for them (DF set)
	uint32_t upTooBig;						// packets from the air too long for the link (dropped): another
											// make's, up to 608 octets of user data (dmr-data.md 12.8)
	uint32_t ownUnreachable;				// from the host to the radio's address or IPGW_ANY_RADIO_IP that no
											// service took: UDP to an unbound port, SCTP (dropped, an ICMP port or
											// protocol unreachable back)
#if USRP_ADPCM
	uint32_t quietDrops;					// from the host while ipGatewayQuiet held all but one port (dropped)
#endif
} ipGatewayStats_t;
void ipGatewayGetStats(ipGatewayStats_t *stats);
// Only UDP to the radio's own address at this port is taken from the host while it is not 0: every other packet
// (TCP, ICMP, other ports, traffic for the air) is dropped and counted, with nothing sent back. A USRP session holds
// it while it keys the radio: the radio's answers share the host line with the stream, and nothing but the stream has
// a use for the link then (usrp-adpcm.md 8). 0 lets everything through again. Built with USRP on a UART host port
// (USRP_ADPCM) only: over USB nothing is held
void ipGatewayQuiet(uint16_t port);
// The octets a host packet (from layer 4 on) takes as the user data of a packet on the air, as the data service will
// build it: the compressed header and the UDP payload when compression takes its ports and the addresses are the
// IDs' (not off-net), else a 20 octet IPv4 header and layer 4; raw data its payload
int ipGatewayAirLength(bool group, bool offNet, uint8_t protocol, const uint8_t *l4, int length);

// No hardware dependencies, so the gateway can be unit tested on a host (see tests/host)
void ipGatewayInit(const uint8_t gatewayMac[6], const uint8_t hostMac[6]);

// An Ethernet frame from the host
void ipGatewayEthernetIn(const uint8_t *frame, int length);

// The host's address: its radio's peripheral network address, 13.<DMR ID> (or the fixed link's), 0 if the ID can't be
// used (0, or in the all unit range's top two: IPGW_ANY_RADIO_IP, the all call)
uint32_t ipGatewayHostIP(void);

// The radio's own address, 12.<DMR ID> (or the fixed link's): the host's router, DHCP server, ping, IPGW_SERIAL_PORT
// and the radio's own services. 0 if the ID can't be used
uint32_t ipGatewayRadioIP(void);

// A fixed link (control station mode, docs/spec/usb-network.md 5.3), chosen at run time: the radio is radioIp, the
// host the next address, both in a /24 (IPGW_FIXED_NETMASK). DHCP gives the host that address with the same option
// 121 routes through the radio (the individual, peripheral, multicast and group ranges), the radio answers ARP for its
// own address only, and packets over the air to the radio's own DMR ID reach the host at its fixed address (the destination is
// rewritten, as a NAT would). One radio per host. 0 (or an address that can't be used: not unicast, a range of the
// gateway's own, or a last octet outside 1-253) goes back to the addressing by DMR ID; false then if it wasn't 0
#define IPGW_FIXED_LINK_DEFAULT	0xC0A80A01u		// 192.168.10.1, the host 192.168.10.2
#define IPGW_FIXED_NETMASK		0xFFFFFF00u
bool ipGatewaySetFixedLink(uint32_t radioIp);
uint32_t ipGatewayFixedLink(void);				// the radio's fixed address, 0 = addressed by DMR ID

// The off-net route (docs/spec/usb-network.md 3.1), any task: unicast from the host to an address outside every range
// above and off the link (not 0/8, loopback, link local, multicast) goes over the air as an individual packet to this
// DMR ID, the radio that routes it on, with the real address in the full IPv4 header (SAP 4) and the TTL one lower
// (a packet with TTL 1 is dropped). 0 (the default): such packets are dropped
void ipGatewaySetOffNetId(uint32_t id);
uint32_t ipGatewayOffNetId(void);

// A UDP datagram received over the air, to the host from the source's individual address. Private data to another radio
// is sent to a MAC address the host doesn't use, so the host ignores it but a packet capture shows it. Group data goes
// to the multicast range. srcIp / dstIp: the IPv4 addresses on the air (host byte order; dmrDataGetUDP gives them).
// Addresses that are the IDs' CAI addresses (dmrDataIdAddress) are delivered as above, and so are a radio's peripheral
// network address (dmrDataPeripheralAddress: the peripheral range; our own ID's is the host's); another one (an
// off-net host's through a gateway radio) is kept: a destination that isn't our ID's address comes to the host when the packet came
// to our ID (we are the gateway; the host routes it on), else to the monitor MAC; a multicast destination to its
// group. Another source must be off-net (not the radio range, the link, the host or the radio), else it is dropped.
// ttl: the TTL on the air, kept for the host (0: dropped). False if the USB IN endpoint is busy.
bool ipGatewayDeliverUDP(bool group, uint32_t dst, uint32_t src, uint32_t srcIp, uint32_t dstIp, uint8_t ttl,
						 uint16_t srcPort, uint16_t dstPort, const uint8_t *payload, int length);

// The same for an IPv4 packet received over the air, from layer 4 on: ICMP, UDP (its checksum is redone for the new
// addresses) and SCTP; other protocols are dropped (true).
bool ipGatewayDeliverIP(bool group, uint32_t dst, uint32_t src, uint32_t srcIp, uint32_t dstIp, uint8_t ttl,
						uint8_t protocol, const uint8_t *l4, int length);

// Raw DMR data received over the air (see IPGW_RAW_PORT), the user data of the packet. False if the USB IN endpoint is busy.
bool ipGatewayDeliverRaw(bool group, uint32_t dst, uint32_t src, const uint8_t *data, int length);

// A monitor record (see IPGW_MONITOR_PORT) to the host
bool ipGatewayDeliverMonitor(const uint8_t *record, int length);

// Bytes from the radio's serial protocol, as one UDP datagram to the host and port that last sent to IPGW_SERIAL_PORT.
// False if the USB IN endpoint is busy; dropped (true) while no host has sent anything yet.
bool ipGatewaySerialOut(const uint8_t *data, int length);

// The radio's own services (core/net: TCP and its services, mDNS, TFTP; core/snmp: SNMP). What comes from the link
// runs in the caller of ipGatewayEthernetIn (the host link task); nothing of theirs is forwarded over the air.
//
// Receive. TCP: segments to the radio's address, from any source (the host, or through it a server the radio
// connected to), go to the one TCP handler, layer 4 on; NULL (the default) drops them. UDP: a datagram from the link to
// the radio's own address, or to the local network control block 224.0.0.0/24 (mDNS: 224.0.0.251), on a bound port
// goes to that port's handler instead of over the air (fromAir false, src / dst the IPv4 addresses); 224.0.0.0/24
// and the radio's address never go over the air, bound or not (an unbound port of the radio's address gets an ICMP port
// unreachable). A port bound with ipGatewayUdpBindAir also takes UDP received over the air for our own DMR ID (the air
// side hands it to ipGatewayUdpFromAir, in the radio task, before the host would get it): fromAir true, src the
// sender's DMR ID, dst our individual address; such a handler must copy and return, never block, and answers over the
// air itself (ipGatewayIPToAir). One small table for every service: bind at start-up (handler NULL unbinds; false if
// the table is full). In use: mDNS 5353, TFTP 69 and its transfer port, SNMP 161 and the debug link 3335 (from the air too)
typedef void (*ipGatewayLocalFn)(uint32_t src, uint32_t dst, const uint8_t *l4, int length);
void ipGatewaySetTCP(ipGatewayLocalFn fn);
#define IPGW_UDP_PORTS			8
#define IPGW_LOCAL_MULTICAST	0xE0000000u		// 224.0.0.0/24, link local: never forwarded (RFC 5771)
typedef void (*ipGatewayUdpHandler)(bool fromAir, uint32_t src, uint16_t srcPort, uint32_t dst, uint16_t dstPort,
									const uint8_t *data, int length);
bool ipGatewayUdpBind(uint16_t port, ipGatewayUdpHandler handler);	// from the link only
bool ipGatewayUdpBindAir(uint16_t port, ipGatewayUdpHandler handler);	// from the link and the air
// A datagram over the air to our own DMR ID: true when a port bound for the air took it. srcIp: its IPv4 source (the
// sender's 12.<ID>, or a host the sender routes for), which the handler reads with ipGatewayUdpAirSource while it runs
bool ipGatewayUdpFromAir(uint32_t srcId, uint32_t srcIp, uint16_t srcPort, uint16_t dstPort, const uint8_t *data,
						 int length);
uint32_t ipGatewayUdpAirSource(void);	// in an air handler's call (fromAir true): the datagram's IPv4 source
//
// Send to the link. One buffer and one path for TCP and UDP: build layer 4 (at most IPGW_LOCAL_MAX bytes) at
// ipGatewayLocalPayload(), in the gateway's frame buffer, then ipGatewaySendLocal it with nothing else sent in
// between (the host link task only). From the radio's own address to dst: the host (any unicast address on the link,
// or beyond it when the host routes), the broadcast address or a multicast group (its multicast MAC), with IP TTL 255
// (mDNS checks it). False if the USB IN endpoint is busy (try again) or the radio has no address yet. UDP: the payload
// at ipGatewayUdpPayload() (IPGW_UDP_PAYLOAD_MAX bytes, after the 8 byte header), or anywhere, then ipGatewayUdpSend
// adds the header and checksum
#define IPGW_LOCAL_MAX		(IPGW_MAX_FRAME - 14 - 20)
#define IPGW_UDP_PAYLOAD_MAX	(IPGW_LOCAL_MAX - 8)
uint8_t *ipGatewayLocalPayload(void);
bool ipGatewaySendLocal(uint8_t protocol, uint32_t dst, int length);
// The same from src, one of the radio's addresses: its own, or IPGW_ANY_RADIO_IP (false for any other)
bool ipGatewaySendLocalFrom(uint8_t protocol, uint32_t src, uint32_t dst, int length);
static inline uint8_t *ipGatewayUdpPayload(void)
{
	return ipGatewayLocalPayload() + 8;
}
bool ipGatewayUdpSend(uint32_t dstIp, uint16_t srcPort, uint16_t dstPort, const uint8_t *payload, int length);

// Provided by the user of the gateway
bool ipGatewaySendFrame(const uint8_t *frame, int length);
uint32_t ipGatewayRadioId(void);
void ipGatewaySerialIn(const uint8_t *data, int length);
// ICMP, UDP or SCTP from the host to a radio ID or talkgroup, from layer 4 on (UDP: header and payload, UDP length bytes).
// srcIp / dstIp: the IPv4 addresses for the air (host byte order). srcIp IPGW_AIR_SRC_PERIPHERAL is the host's
// peripheral network address on the air, 13.<the ID it goes from> (dmrDataPeripheralAddress), so that answers come
// back to the host; on a fixed link IPGW_AIR_SRC_OURS, the radio's own (12.<the ID>): a fixed address means nothing on
// the air. Both are resolved when the packet goes, with the channel's ID then. The user may send
// the host's as its radio's own too (control station passthrough: the PC answers for the radio). dstIp is the
// destination ID's CAI address (dmrDataIdAddress), a radio's peripheral network address, or an off-net address for
// the off-net route. ttl: the IPv4 TTL
// on the air (the host's; 0: the radio's own default; a talkgroup always gets 1)
#define IPGW_AIR_SRC_OURS		0u
#define IPGW_AIR_SRC_PERIPHERAL	1u
bool ipGatewayIPToAir(bool group, uint32_t dst, uint32_t srcIp, uint32_t dstIp, uint8_t ttl, uint8_t protocol,
					  const uint8_t *l4, int length);
// The payload of a datagram from the host to IPGW_RAW_PORT, to go over the air as the user data of a packet
bool ipGatewayRawToAir(bool group, uint32_t dst, const uint8_t *data, int length);

#endif
