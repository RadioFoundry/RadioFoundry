// SPDX-License-Identifier: MIT
// RT-4D K1-hosted diagnostic update functions.
#ifndef RFOUNDRY_RT4D_UPDATE_K1_H
#define RFOUNDRY_RT4D_UPDATE_K1_H

#include <stdint.h>

// Resident flash updater (linked in the .updater region; never erased by the K1 self-update).
// Entered from the KISS vendor command 0x0B with payload "AT32". Does not return.
// rt4d_updater_entry is at the fixed start of .updater (0x0803E000): app-only K1 updates preserve the
// resident updater, so apps must call this stable entry, not the moving helper body address.
void rt4d_updater_entry(void) __attribute__((noreturn));
void rt4d_k1_updater_main(void) __attribute__((noreturn));

// Clean K1 <-> HF6853 bootloader bridge for DMR-module firmware update; red LED on, no debug text.
void rt4d_baseband_dmr_update_enter(void);
void rt4d_baseband_dmr_update_exit(void);

// Shared protocol constants (host tools mirror these).
#define RT4D_KUPD_APP_BASE	0x08002800u
#define RT4D_KUPD_APP_LIMIT	0x0803E000u
#define RT4D_KUPD_UPD_BASE	0x0803E000u
#define RT4D_KUPD_UPD_SIZE	0x00002000u
#define RT4D_KUPD_PAGE_SIZE	0x00000800u
#define RT4D_KUPD_MAX_DATA	512u
#define RT4D_KUPD_SYNC0		0xA5u
#define RT4D_KUPD_SYNC1		0x5Au
#define RT4D_KUPD_T_INFO	0x01u
#define RT4D_KUPD_T_ERASE	0x02u
#define RT4D_KUPD_T_WRITE	0x03u
#define RT4D_KUPD_T_READ	0x04u
#define RT4D_KUPD_T_FINISH	0x05u
#define RT4D_KUPD_T_REBOOT	0x06u
#define RT4D_KUPD_ST_OK		0x00u

#endif
