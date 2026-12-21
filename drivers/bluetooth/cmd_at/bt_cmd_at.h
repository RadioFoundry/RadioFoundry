// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT+ command set (docs/spec/bluetooth.md 2): a board whose module speaks it lists drivers/bluetooth/cmd_at in its
// board.mk and names it in its port (bt_port_t cmdset)
#ifndef BT_CMD_AT_H
#define BT_CMD_AT_H

#include "bluetooth/bt_cmdset.h"

extern const bt_cmdset_t bt_cmdset_at;

#endif
