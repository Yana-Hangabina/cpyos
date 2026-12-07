#include "cpyos_sd.h"

#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "config.h"
#include "metalio_sd.h"

#include <driver/gpio.h>
#include <driver/sdmmc_defs.h>
#include <driver/sdmmc_host.h>
#include <esp_attr.h>
#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <esp_private/esp_cache_private.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <esp_log.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#include <inttypes.h>
#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "CPYOS-SD";
static sdmmc_card_t *s_card = nullptr;

// Mount profiles, safest first for the default build.
//
// The official Metalio image keeps SDMMC_HOST_DEFAULT (20 MHz); this board's
// 4-bit routing has no margin to spare at 40 MHz. A card can mount and pass a
// 512-byte read at 40 and still fail the first sustained multi-block write --
// exactly the "shelf and TOC read, section cache never indexes" pattern. 40 is
// therefore bench-only (compile with -DCPYOS_SD_ALLOW_40MHZ) and never the
// default; 20 is what the same card is proven to write under the stock image.
#ifndef CPYOS_SD_ALLOW_40MHZ
#define CPYOS_SD_ALLOW_40MHZ 0
#endif
typedef struct {
    int khz;
    int width;
} SdProfile;
static const SdProfile kProfiles[] = {
#if CPYOS_SD_ALLOW_40MHZ
    {40000, 4},
#endif
    {20000, 4}, {10000, 4}, {5000, 4}, {1000, 4}, {5000, 1}, {1000, 1},
};
static const size_t kProfileCount = sizeof(kProfiles) / sizeof(kProfiles[0]);
#if CPYOS_SD_ALLOW_40MHZ
static const size_t kDefaultProfileIndex = 1;  // 20 MHz even in the bench build
#else
static const size_t kDefaultProfileIndex = 0;
#endif
static const uint32_t kProfileCookie = 0x53445000u;  // "SDP" | fingerprint << 8 | index

// Lives in RTC memory so a demoted clock survives soft resets and deep sleep.
// The stored layout is cookie | fingerprint<<8 | index; the fingerprint lets a
// swapped-in card fall back to the default profile on the following boot
// instead of inheriting the previous card's slow clock.
RTC_DATA_ATTR static uint32_t s_sdProfileMemory;

// Set by the host transaction hook for any failed data block transfer. The
// health task consumes it; no periodic write probe is needed.
static atomic_bool s_sdIoError = false;
// The filesystem itself refused the write (EROFS/EACCES/ENOSPC): remounting
// will not help and must not loop.
static bool s_sdWriteProtected = false;
// Why the read-only verdict was taken. A failed 4 KiB write test (read-back
// mismatch) is NOT the same fact as EROFS/EACCES/ENOSPC: the field has seen the
// test fail while a raw POSIX 4 KiB write and a later plain remount both work
// (2026-12-04 and again 2026-12-07). Only the test verdict is escapable.
static bool s_sdReadOnlyByTest = false;

static bool sdProfileCookieValid(const uint32_t stored) { return (stored & 0xFFFF0000u) == kProfileCookie; }

static size_t sdPreferredProfile() {
    const uint32_t stored = s_sdProfileMemory;
    const size_t index = stored & 0xFFu;
    if (sdProfileCookieValid(stored) && index < kProfileCount) return index;
    return kDefaultProfileIndex;
}

static uint8_t sdCardFingerprint() {
    if (s_card == nullptr) return 0;
    uint32_t hash = 2166136261u;
    // cid.name is a fixed 8-byte field and is not guaranteed NUL-terminated.
    for (size_t i = 0; i < sizeof(s_card->cid.name) && s_card->cid.name[i] != 0; ++i) {
        hash = (hash ^ (uint8_t)s_card->cid.name[i]) * 16777619u;
    }
    hash = (hash ^ (uint32_t)s_card->csd.capacity) * 16777619u;
    return (uint8_t)(hash >> 24);
}

static void sdStoreProfile(const size_t index, const uint8_t fingerprint) {
    if (index >= kProfileCount) return;
    s_sdProfileMemory = kProfileCookie | ((uint32_t)fingerprint << 8) | (uint32_t)index;
}

// A successful mount records the profile for this card. A different card resets
// the hint to the default for the *next* boot (this boot keeps the profile that
// actually mounted).
static void sdRememberMountedProfile(const size_t index) {
    const uint8_t fingerprint = sdCardFingerprint();
    const uint32_t stored = s_sdProfileMemory;
    const bool sameCard =
        sdProfileCookieValid(stored) && (uint8_t)((stored >> 8) & 0xFFu) == fingerprint;
    if (sdProfileCookieValid(stored) && !sameCard) {
        ESP_LOGW(TAG, "SD card changed; probing the default profile on the next boot");
        sdStoreProfile(kDefaultProfileIndex, fingerprint);
        return;
    }
    sdStoreProfile(index, fingerprint);
}

// A write failure means the current clock profile is suspect: the next mount
// starts one step slower and stays there if that profile verifies.
void cpyos_sd_demote_profile(void) {
    const size_t current = sdPreferredProfile();
    if (current + 1 >= kProfileCount) return;
    const uint32_t stored = s_sdProfileMemory;
    const uint8_t fingerprint =
        sdProfileCookieValid(stored) ? (uint8_t)((stored >> 8) & 0xFFu) : sdCardFingerprint();
    sdStoreProfile(current + 1, fingerprint);
    ESP_LOGW(TAG, "SD profile demoted to %d kHz/%d-bit for the next mount", kProfiles[current + 1].khz,
             kProfiles[current + 1].width);
}

bool cpyos_sd_is_write_protected(void) { return s_sdWriteProtected; }
bool cpyos_sd_readonly_is_escapable(void) { return s_sdWriteProtected && s_sdReadOnlyByTest; }

bool cpyos_sd_take_io_error(void) { return atomic_exchange(&s_sdIoError, false); }

// Bench hook: makes the next health pass see a data error without touching the
// bus, so the recovery path stays testable now that the 8-byte write probe is
// gone (a periodic write is itself a write-amplification and can cause the very
// wedge it is meant to detect).
void cpyos_sd_note_io_error(void) { atomic_store(&s_sdIoError, true); }

// The vendor app hooks the host transaction the same way: it records only data
// transfer errors, so a failed CMD8/ACMD41 during probing does not look like a
// wedged write path.
static esp_err_t sdTransaction(int slot, sdmmc_command_t *cmd) {
    const esp_err_t err = sdmmc_host_do_transaction(slot, cmd);
    if ((err != ESP_OK || cmd->error != ESP_OK) && cmd->datalen > 0 &&
        (cmd->opcode == MMC_READ_BLOCK_SINGLE || cmd->opcode == MMC_READ_BLOCK_MULTIPLE ||
         cmd->opcode == MMC_WRITE_BLOCK_SINGLE || cmd->opcode == MMC_WRITE_BLOCK_MULTIPLE)) {
        atomic_store(&s_sdIoError, true);
        ESP_LOGE(TAG, "data I/O failed: op=%" PRIu32 " err=0x%x cmd_error=0x%x bytes=%zu", cmd->opcode, err,
                 cmd->error, cmd->datalen);
    }
    return err;
}

void MetalioSd_ReleaseHold(void) {
    const gpio_num_t pins[] = {SDMMC_CLK_PIN, SDMMC_CMD_PIN, SDMMC_D0_PIN,
                               SDMMC_D1_PIN, SDMMC_D2_PIN, SDMMC_D3_PIN};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        gpio_hold_dis(pins[i]);
    }
}

// Runtime recovery for the SD write wedge.
//
// A write that times out (CMD13 status 0x107) leaves the host in a state where
// every later write fails for the rest of the boot, while reads keep working.
// cpyos_sd_remount_verified() is the recovery for that state; the plain
// cpyos_sd_remount() is the wake path (no write test on every light-sleep exit).
// Both abandon every FATFS handle, so the caller must have parked them first.

bool cpyos_sd_is_mounted(void) { return s_card != nullptr; }

sdmmc_card_t *cpyos_sd_card(void) { return s_card; }

bool cpyos_sd_release_for_usb(void) {
    if (s_card == nullptr) return false;
    const BYTE pdrv = ff_diskio_get_pdrv_card(s_card);
    if (pdrv == 0xFF) {
        ESP_LOGE(TAG, "SD card has no FatFs drive to release");
        return false;
    }
    char drive[3] = {(char)('0' + pdrv), ':', 0};
    f_mount(NULL, drive, 0);
    ff_diskio_unregister(pdrv);
    esp_vfs_fat_unregister_path("/sdcard");
    ESP_LOGW(TAG, "SD detached from the app for USB mass storage");
    return true;
}

// SD transport policy mirrors the reference implementation for this exact board
// (kiikoread rc110, board metalio47). Its comments carry the field evidence:
//
//   * DMA stays in INTERNAL RAM: a 4096-byte aligned buffer owned here, the
//     SDK's own aligned allocation disabled, and every caller buffer checked for
//     internal placement. Handing the S31 external (PSRAM) memory for SD DMA is
//     the documented source of data corruption, and a bad data CRC surfaces
//     later as a dead card, not as a write error.
//   * A failed VFS mount already releases the host it created; the ladder must
//     NOT deinit again (that stops the SD clock at an arbitrary point, which is
//     how a healthy card got wedged into INVALID_CRC for the rest of a boot).
//   * 4-bit 20 MHz first, matching the stock image (SDMMC_HOST_DEFAULT); the
//     ladder only steps down. 40 MHz is bench-only. 1-bit profiles must clear
//     D1..D3 to GPIO_NUM_NC or the pads keep their previous direction.
//   * After mounting, prove the card really works (CMD13, one sector read, FAT
//     root listing, and a 4 KiB write/read-back) before any consumer sees it:
//     the reader's first sustained multi-block transfer is the section cache,
//     so a read-only check accepts cards that cannot write.
static void *s_sd_dma = NULL;

static bool sd_internal_dma_buffer(int slot, const void *buffer, size_t bytes) {
    return esp_ptr_internal(buffer) && sdmmc_host_check_buffer_alignment(slot, buffer, bytes);
}

static esp_err_t prepare_sd_dma(sdmmc_host_t *host) {
    const uint32_t caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    size_t alignment = 0;
    esp_err_t err = esp_cache_get_alignment(caps, &alignment);
    if (err != ESP_OK) {
        return err;
    }
    if (alignment < 4) {
        alignment = 4;
    }
    if (s_sd_dma == NULL) {
        s_sd_dma = heap_caps_aligned_alloc(alignment, 4096, caps);
        if (s_sd_dma == NULL) {
            ESP_LOGE(TAG, "SD DMA buffer: no internal DMA memory");
            return ESP_ERR_NO_MEM;
        }
        ESP_LOGI(TAG, "SD DMA buffer: 4096 B internal, %u-byte aligned", (unsigned)alignment);
    }
    host->flags &= ~SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF;
    host->check_buffer_alignment = sd_internal_dma_buffer;
    host->dma_aligned_buffer = s_sd_dma;
    host->unaligned_multi_block_rw_max_chunk_size = 8;
    host->do_transaction = sdTransaction;
    return ESP_OK;
}

static void configure_sd_bus(sdmmc_host_t *host, sdmmc_slot_config_t *slot, const int khz, const int width) {
    *slot = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    host->slot = SDMMC_HOST_SLOT_0;
    host->max_freq_khz = khz;
    // IDF 6.1 defaults: 1000 ms for an ordinary command (the CMD13 sent after
    // every write) and 5000 ms for a write. The 2026-11-10 note claimed a
    // 2000 ms override here, but that line never reached this file; 2000 would
    // also shorten the write budget. 5000 keeps writes unchanged and gives the
    // following CMD13 the same headroom a slow card flush needs.
    host->command_timeout_ms = 5000;
    slot->width = width;
    slot->clk = SDMMC_CLK_PIN;
    slot->cmd = SDMMC_CMD_PIN;
    slot->d0 = SDMMC_D0_PIN;
    slot->d1 = width == 4 ? SDMMC_D1_PIN : GPIO_NUM_NC;
    slot->d2 = width == 4 ? SDMMC_D2_PIN : GPIO_NUM_NC;
    slot->d3 = width == 4 ? SDMMC_D3_PIN : GPIO_NUM_NC;
    slot->cd = GPIO_NUM_NC;
    slot->wp = GPIO_NUM_NC;
    // The carrier does not guarantee external pull-ups on CMD/DAT.
    slot->flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (width == 1) {
        host->flags &= ~(SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_8BIT);
        host->flags |= SDMMC_HOST_FLAG_1BIT;
    } else {
        host->flags &= ~(SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_8BIT);
        host->flags |= SDMMC_HOST_FLAG_4BIT;
    }
}

// CMD13 + one real sector read + a FAT root listing: the three things a broken
// card or a half-negotiated bus gets wrong while still reporting a successful
// mount.
static bool verify_mounted_card(void) {
    if (sdmmc_get_status(s_card) != ESP_OK) {
        ESP_LOGW(TAG, "verify: CMD13 failed");
        return false;
    }
    if (s_card->csd.sector_size != 512) {
        ESP_LOGW(TAG, "verify: unexpected sector size %u", (unsigned)s_card->csd.sector_size);
        return false;
    }
    if (sdmmc_read_sectors(s_card, s_sd_dma, 0, 1) != ESP_OK) {
        ESP_LOGW(TAG, "verify: sector read failed");
        return false;
    }
    const BYTE pdrv = ff_diskio_get_pdrv_card(s_card);
    if (pdrv == 0xFF) {
        ESP_LOGW(TAG, "verify: card has no FatFs drive");
        return false;
    }
    char path[8];
    snprintf(path, sizeof(path), "%u:", (unsigned)pdrv);
    FF_DIR root;
    if (f_opendir(&root, path) != FR_OK) {
        ESP_LOGW(TAG, "verify: FAT root open failed");
        return false;
    }
    FILINFO entry;
    const int read_error = f_readdir(&root, &entry);
    const int close_error = f_closedir(&root);
    return read_error == FR_OK && close_error == FR_OK;
}

// The reader's first sustained multi-block transfer is the section cache, not a
// 512-byte read. Without this test a card that mounts and reads at one clock but
// cannot write is accepted, and every book open fails with "索引失败：图书无效"
// even though the same card writes under the stock 20 MHz image.
typedef enum { SD_WRITE_OK, SD_WRITE_READ_ONLY, SD_WRITE_FAILED } sd_write_verify_t;

static sd_write_verify_t verify_card_write(void) {
    static const char *kPath = "/sdcard/.cpyos_sdwrite";
    const size_t bytes = 4096;
    int fd = open(kPath, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        const int err = errno;
        ESP_LOGW(TAG, "write test: open failed errno=%d", err);
        return (err == EROFS || err == EACCES || err == ENOSPC) ? SD_WRITE_READ_ONLY : SD_WRITE_FAILED;
    }
    uint8_t *buf = (uint8_t *)s_sd_dma;  // 4 KiB internal, DMA/cache aligned
    for (size_t i = 0; i < bytes; ++i) buf[i] = (uint8_t)(0xA5u ^ i);

    bool ok = true;
    size_t off = 0;
    while (off < bytes) {
        const ssize_t n = write(fd, buf + off, bytes - off);
        if (n <= 0) {
            ok = false;
            break;
        }
        off += (size_t)n;
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (!ok) {
        const int err = errno;
        ESP_LOGW(TAG, "write test: write failed errno=%d", err);
        unlink(kPath);
        return (err == EROFS || err == EACCES || err == ENOSPC) ? SD_WRITE_READ_ONLY : SD_WRITE_FAILED;
    }

    fd = open(kPath, O_RDONLY);
    if (fd < 0) {
        ESP_LOGW(TAG, "write test: reopen failed errno=%d", errno);
        unlink(kPath);
        return SD_WRITE_FAILED;
    }
    size_t got = 0;
    while (ok && got < bytes) {
        const ssize_t n = read(fd, buf + got, bytes - got);
        if (n <= 0) ok = false;
        else got += (size_t)n;
    }
    close(fd);
    if (ok && got != bytes) ok = false;
    for (size_t i = 0; ok && i < bytes; ++i) {
        if (buf[i] != (uint8_t)(0xA5u ^ i)) ok = false;
    }
    unlink(kPath);
    if (!ok) ESP_LOGW(TAG, "write test: read-back mismatch");
    return ok ? SD_WRITE_OK : SD_WRITE_FAILED;
}

static esp_err_t sd_mount_profile(sdmmc_host_t *host, const int native_flags, const SdProfile profile,
                                  const esp_vfs_fat_sdmmc_mount_config_t *cfg) {
    host->flags = native_flags;
    sdmmc_slot_config_t slot;
    configure_sd_bus(host, &slot, profile.khz, profile.width);
    s_card = nullptr;
    return esp_vfs_fat_sdmmc_mount("/sdcard", host, &slot, cfg, &s_card);
}

static bool sd_mount_card(const bool writeVerify) {
    if (s_card != nullptr) return true;
    s_sdWriteProtected = false;
    s_sdReadOnlyByTest = false;
    // Failures during the ladder are expected; they must not look like a wedge
    // to the health task after a lower profile succeeds.
    atomic_store(&s_sdIoError, false);

    esp_vfs_fat_sdmmc_mount_config_t cfg = {
        .format_if_mount_failed = false,
        .max_files = 16,
        .allocation_unit_size = 16 * 1024,
    };

    MetalioSd_ReleaseHold();
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    if (prepare_sd_dma(&host) != ESP_OK) return false;
    const int native_flags = host.flags;

    // Start at the profile that last verified (RTC), step to safer ones on
    // failure, wrapping once so a changed card is not trapped at a slow setting.
    const size_t first = sdPreferredProfile();
    int readOnlyIndex = -1;
    int lastReadVerified = -1;
    esp_err_t lastErr = ESP_FAIL;

    for (size_t attempt = 0; attempt < kProfileCount; ++attempt) {
        const size_t index = (first + attempt) % kProfileCount;
        const SdProfile profile = kProfiles[index];
        const esp_err_t mountErr = sd_mount_profile(&host, native_flags, profile, &cfg);
        if (mountErr != ESP_OK) {
            lastErr = mountErr;
            ESP_LOGW(TAG, "%d-bit SD mount at %d kHz failed: %s (attempt %u)", profile.width, profile.khz,
                     esp_err_to_name(mountErr), (unsigned)attempt + 1);
            if (mountErr == ESP_ERR_NO_MEM || mountErr == ESP_ERR_INVALID_ARG) break;
            if (attempt + 1 < kProfileCount) vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        if (!verify_mounted_card()) {
            ESP_LOGW(TAG, "read verify failed at %d kHz/%d-bit; stepping down", profile.khz, profile.width);
            esp_vfs_fat_sdcard_unmount("/sdcard", s_card);
            s_card = nullptr;
            continue;
        }
        lastReadVerified = (int)index;
        if (!writeVerify) {
            // Wake/plain remount: the card was already write-verified when it was
            // first mounted, and a 4 KiB write on every light-sleep exit is not
            // free.
            sdRememberMountedProfile(index);
            atomic_store(&s_sdIoError, false);
            ESP_LOGI(TAG, "mounted %d-bit SD at %d kHz (attempt %u, no write test)", profile.width, profile.khz,
                     (unsigned)attempt + 1);
            return true;
        }
        const sd_write_verify_t write = verify_card_write();
        if (write == SD_WRITE_OK) {
            sdRememberMountedProfile(index);
            atomic_store(&s_sdIoError, false);
            ESP_LOGI(TAG, "mounted + write-verified %d-bit SD at %d kHz (attempt %u)", profile.width, profile.khz,
                     (unsigned)attempt + 1);
            sdmmc_card_print_info(stdout, s_card);
            return true;
        }
        esp_vfs_fat_sdcard_unmount("/sdcard", s_card);
        s_card = nullptr;
        if (write == SD_WRITE_READ_ONLY) {
            // Write-protect and a full volume are properties of the card, not
            // the clock; do not hammer the rest of the ladder.
            readOnlyIndex = (int)index;
            ESP_LOGW(TAG, "SD at %d kHz is write-protected or full; read-only fallback", profile.khz);
            break;
        }
        ESP_LOGW(TAG, "write verify failed at %d kHz/%d-bit; stepping down", profile.khz, profile.width);
    }

    // A card that reads but cannot write at any profile stays mounted read-only
    // so browsing still works; every open then reports a storage error instead
    // of the reader pretending the book is invalid.
    const int fallback = readOnlyIndex >= 0 ? readOnlyIndex : lastReadVerified;
    if (fallback >= 0) {
        const SdProfile profile = kProfiles[(size_t)fallback];
        const esp_err_t mountErr = sd_mount_profile(&host, native_flags, profile, &cfg);
        if (mountErr == ESP_OK && verify_mounted_card()) {
            s_sdWriteProtected = true;
            s_sdReadOnlyByTest = readOnlyIndex < 0;
            atomic_store(&s_sdIoError, false);
            ESP_LOGW(TAG, "mounted %d-bit SD at %d kHz read-only; writes will report a storage error",
                     profile.width, profile.khz);
            return true;
        }
        if (s_card != nullptr) {
            esp_vfs_fat_sdcard_unmount("/sdcard", s_card);
            s_card = nullptr;
        }
        if (mountErr != ESP_OK) lastErr = mountErr;
    }

    ESP_LOGE(TAG, "SD mount failed for every profile (%s)", esp_err_to_name(lastErr));
    return false;
}

static bool sd_remount_internal(const bool writeVerify) {
    if (s_card != nullptr) {
        const esp_err_t err = esp_vfs_fat_sdcard_unmount("/sdcard", s_card);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "remount: unmount failed: %s", esp_err_to_name(err));
            return false;
        }
        s_card = nullptr;
    }
    return sd_mount_card(writeVerify);
}

bool cpyos_sd_mount(void) { return sd_mount_card(true); }

// Wake path: mount at the remembered profile but do not write on every resume.
bool cpyos_sd_remount(void) { return sd_remount_internal(false); }

// Write-failure recovery: re-verify the demoted profile with a real write so a
// marginal clock is not accepted again.
bool cpyos_sd_remount_verified(void) { return sd_remount_internal(true); }
