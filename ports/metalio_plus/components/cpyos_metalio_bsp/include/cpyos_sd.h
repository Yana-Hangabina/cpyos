#pragma once

#include <stdbool.h>
#include <sdmmc_cmd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Mount the Plus microSD card (SDMMC slot 0, 4-bit) at /sdcard. */
bool cpyos_sd_mount(void);

/* True once cpyos_sd_mount() succeeded. */
bool cpyos_sd_is_mounted(void);

/* Demote the remembered mount profile one step. Called after a data I/O
 * failure so the next mount does not repeat the same clock experiment. */
void cpyos_sd_demote_profile(void);

/* True when the card mounted only after the filesystem refused the write test
 * (write-protect switch or full volume). Recovery must not remount-loop. */
bool cpyos_sd_is_write_protected(void);
// True when the read-only verdict came from the mount-time write test rather than
// from a card that reported EROFS/EACCES/ENOSPC. Only that verdict is escapable.
bool cpyos_sd_readonly_is_escapable(void);

/* Consume a failed data-block transfer recorded by the SDMMC host hook. */
bool cpyos_sd_take_io_error(void);

/* Bench hook: make the next health pass see a data error without touching the
 * bus (the periodic 8-byte write probe is gone). */
void cpyos_sd_note_io_error(void);

// Wake/plain remount: re-runs the ladder at the remembered profile. Used after
// light sleep, where a write test on every resume would be pure write
// amplification.
bool cpyos_sd_remount(void);

// Write-failure recovery: demote the profile (caller) and re-run the ladder with
// the write test, so a marginal clock is not accepted again.
bool cpyos_sd_remount_verified(void);

/* Initialized card descriptor (nullptr when not mounted). */
sdmmc_card_t *cpyos_sd_card(void);

/* Detach the app's FAT/VFS from the card WITHOUT deinitializing the SDMMC host
 * or the card, so a USB MSC LUN can own the raw sectors. The app must stop
 * using /sdcard afterwards; rebooting restores normal storage. */
bool cpyos_sd_release_for_usb(void);

#ifdef __cplusplus
}
#endif
