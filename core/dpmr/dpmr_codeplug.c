// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR channels in the codeplug (dpmr_codeplug.h, docs/spec/dpmr-codeplug.md): reading and writing the stored
// records. Their bytes are dpmr_chan.c's
#include "config.h"
#include "dpmr/dpmr_codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"

#if CONFIG_DPMR

uint32_t dpmr_own_load(void)
{
	uint8_t b[DPMR_CP_OWN_LEN + 5u];

	return dpmr_own_decode(b, codeplug_mode_settings(CODEPLUG_KIND_DPMR, b, sizeof b), codeplug_dmr_id());
}

bool dpmr_chan_load(uint16_t number, const channel_t *ch, dpmr_chan_t *out)
{
	uint8_t b[DPMR_CP_CHAN_LEN + 8u + CODEPLUG_TAG_HEAD_MAX];
	const int cap = (int)(sizeof b - CODEPLUG_TAG_HEAD_MAX);
	int len;

	if (ch->kind != CODEPLUG_KIND_DPMR)
		return false;
	len = codeplug_tag_params(number, ch, b, (uint16_t)cap);
	if (len < 0)
		return false;
	dpmr_chan_decode(b, len < cap ? len : cap, out);
	return true;
}

bool dpmr_chan_save(uint16_t number, const channel_t *ch, const dpmr_chan_t *dc)
{
	channel_t c = *ch;
	uint8_t blk[DPMR_CP_CHAN_LEN];
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_DPMR, .system = CODEPLUG_SYSTEM_NONE,
			     .flags = ch->rx_only ? 0u : CODEPLUG_TAG_TX };

	// The safe stand-in: DMR, receive only (the tag carries transmit allowed)
	c.kind = CODEPLUG_KIND_DPMR;
	c.system = CODEPLUG_SYSTEM_NONE;
	c.mode = RADIO_MODE_DMR;
	c.rx_only = true;
	dpmr_chan_encode(dc, blk);
	return codeplug_set_channel(number, &c) && (codeplug_tag_rewrite(number, c.name, &t, blk, sizeof blk) ||
						     codeplug_tag_write(number, c.name, &t, blk, sizeof blk));
}

#endif	// CONFIG_DPMR
