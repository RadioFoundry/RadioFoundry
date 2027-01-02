// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the page shows of a finished or stopped copy of an SPI NAND (nandcopy.js), in the Back Up task.

import { h, t, num, notice, button, download } from "./dom.js";

// What a finished copy of the radio's data memory needs said, or null: bytes that may be wrong (nandcopy.js doubtful)
// and the number of blocks the chip's own table lists as bad (bad). And the button that saves the copy's log: its text,
// taken once, so that no button keeps the copy of the NAND in memory. Null with no log
export const doubtNotice = (bytes, bad = 0) => (bytes || bad ? h("div", {},
	bad ? notice(t("flash.nand.bad_known", { n: bad })) : null,
	bytes ? notice(t("flash.nand.doubt", { kb: num(Math.round(bytes / 1024)) })) : null) : null);
export const logButton = (log) => (log ? h("div", { class: "actions" }, button(t("flash.nand.save_log"), () => download("radiofoundry-backup-log.txt", log, "text/plain"))) : null);
