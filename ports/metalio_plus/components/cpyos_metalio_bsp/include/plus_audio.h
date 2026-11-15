#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Speaker / microphone path for the Metalio E-INK4 Plus.
 *
 * The board has no codec the ESP drives directly: a BH1098G Bluetooth audio SoC
 * owns the I2S clocks and the analog path. Audio only works after the ESP puts
 * it in "mode 1" over UART1, which is exactly what the vendor firmware does
 * (metalio-vendor: main/boards/metalio-e-ink4-plus/periph/metalio_audio.cc and
 * main/boards/common/audio/bt_audio_codec.cc, MIT, (c) 2025 Shenzhen Xinzhi
 * Future Technology Co., Ltd. / Project Contributors). The command sequence,
 * the 700 ms power settle, the 32-bit stereo slave I2S format and the >>12
 * output scaling below are ported from those files unchanged.
 *
 * Pins (vendor config.h): UART1 TX=GPIO39 RX=GPIO38 115200; I2S BCLK=42
 * WS=43 DOUT=44 DIN=45; PA enable = TCA9555 P0.4 (NS4150B), active high.
 */

typedef enum {
    PLUS_AUDIO_NOT_READY = 0, /* worker not started or BT rail unpowered */
    PLUS_AUDIO_INITIALIZING,
    PLUS_AUDIO_READY,
    PLUS_AUDIO_FAILED, /* this power cycle gave up after the retries */
} plus_audio_state_t;

/* Start the background mode handshake (BT power reset, AT+RX=2, AT+MODE=1).
 * Returns immediately; poll plus_audio_wait_ready() before streaming. */
esp_err_t plus_audio_init(void);

plus_audio_state_t plus_audio_state(void);
bool plus_audio_mode_ready(void);

/* Restart a handshake that finished in PLUS_AUDIO_FAILED. The I2S DMA pool can
 * be exhausted by a concurrent Wi-Fi scan (i2s_alloc_dma_desc: NO_MEM), which
 * used to disable audio for the rest of the power cycle. Returns ESP_OK when a
 * retry was started (or audio is already up), ESP_ERR_INVALID_STATE otherwise. */
esp_err_t plus_audio_retry(void);

/* Wait until the mode is confirmed. Starts the handshake on first use.
 * Returns false on timeout or when this power cycle already failed. */
bool plus_audio_wait_ready(int timeout_ms);

/* Amplifier enable (TCA P0.4). Callers that stream PCM get it toggled for them
 * by plus_audio_write_pcm(). */
esp_err_t plus_audio_pa(bool on);

/* Speaker: mono int16 PCM. The sample rate must be plus_audio_sample_rate()
 * (the BH1098 provides a fixed 16 kHz clock in mode 1). Returns frames
 * written, or -1 when the path is not ready. */
int plus_audio_write_pcm(const int16_t* mono, int samples);

/* Microphone: fills interleaved int16 stereo frames (mic + reference), which is
 * what the vendor codec returns; returns frames read, 0 on timeout, -1 when
 * not ready. */
int plus_audio_read_mic(int16_t* interleaved, int frames);

int plus_audio_sample_rate(void);

/* Output volume 0..100 (vendor mapping: gain = (v/100)^2 * 65536). */
void plus_audio_set_volume(int percent);

/* Drop the mode claim after the BT rail was cut (sleep / power off). */
void plus_audio_shutdown(void);

#ifdef __cplusplus
}
#endif
