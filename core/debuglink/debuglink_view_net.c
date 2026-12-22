// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The net view section: the radio's own services over TCP (docs/spec/tcp-services.md); "net.built=0" without any of
// them. The net_tcp section: the TCP and network link counters. The net_svc section: mDNS and TFTP (mdns.md, tftp.md),
// and the UDP to the radio's address no service took (usb-network.md 3)
#include "config.h"
#include "debuglink/debuglink.h"
#if CONFIG_NET_LOCAL
#include "net/net.h"
#endif
#if CONFIG_NET_TCP
#include "net/tcp.h"
#endif
#if CONFIG_MDNS || CONFIG_TFTP
#include "net/net_services.h"
#endif
#if CONFIG_DMR_IP_GATEWAY
#include "dmr/ipGateway.h"
#endif

void debuglink_view_net(dl_text_t *t)
{
#if CONFIG_NET_LOCAL
	net_view(t);
#else
	dl_text(t, "net.built=0\n");
#endif
}

// Its own section: with the TCP services' keys the net section outgrew a reply
void debuglink_view_net_tcp(dl_text_t *t)
{
#if CONFIG_NET_TCP
	tcp_stats_t s;

	tcp_get_stats(&s);
	dl_text(t, "tcp.open=%u\ntcp.segs_in=%u\ntcp.segs_out=%u\n", (unsigned)tcp_open_count(), (unsigned)s.segs_in,
		(unsigned)s.segs_out);
	dl_text(t, "tcp.retransmits=%u\ntcp.rst_out=%u\ntcp.bad_checksum=%u\n", (unsigned)s.retransmits,
		(unsigned)s.rst_out, (unsigned)s.bad_checksum);
	dl_text(t, "tcp.accepted=%u\ntcp.refused=%u\ntcp.no_slot=%u\ntcp.timeouts=%u\n", (unsigned)s.accepted,
		(unsigned)s.refused, (unsigned)s.no_slot, (unsigned)s.timeouts);
#endif
#if CONFIG_NET_LOCAL
	net_link_view(t);
#else
	dl_text(t, "net_tcp.built=0\n");
#endif
}

#if CONFIG_DMR_IP_GATEWAY
// Not inlined: the stats copy stays off the host task's deepest path (docs/dev/stack-check.md)
__attribute__((noinline)) static void unreachable_line(dl_text_t *t)
{
	ipGatewayStats_t gs;

	ipGatewayGetStats(&gs);
	dl_text(t, "net_svc.unreachable=%u\n", (unsigned)gs.ownUnreachable);
#if USRP_ADPCM
	dl_text(t, "net_svc.quiet_drops=%u\n", (unsigned)gs.quietDrops);
#endif
}
#endif

// Its own section: with the TCP services' keys the net section outgrew a reply (truncated=1 before mdns.*)
void debuglink_view_net_svc(dl_text_t *t)
{
#if CONFIG_DMR_IP_GATEWAY
	unreachable_line(t);
#endif
#if CONFIG_MDNS || CONFIG_TFTP
	net_services_view(t);
#endif
#if !(CONFIG_MDNS || CONFIG_TFTP)
	dl_text(t, "net_svc.built=0\n");
#endif
}
