#include "plus_audio.h"

#include <stdatomic.h>
#include <string.h>

#include <driver/gpio.h>
#include <driver/i2s_std.h>
#include <driver/uart.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "config.h"
#include "epd_board_metalio_eink4_plus.h"

/* Ported from the vendor firmware (MIT): metalio_audio.cc / bt_audio_codec.cc.
 * The command sequence, retry count, settle times and I2S slot format are
 * identical; only the plumbing (no SimpleUart observer, no AudioCodec base
 * class) is CPYOS-specific. */

#define TAG "PLUS-AUD"

#define AUDIO_UART UART_NUM_1
#define AUDIO_UART_BAUD 115200

#define AUDIO_I2S_PORT I2S_NUM_0
#define AUDIO_DMA_DESC_NUM 4
#define AUDIO_DMA_FRAME_NUM 240

static const int kSampleRate = 16000;
static const int kRetries = 3;
static const int kAckTimeoutMs = 1000;
static const int kBootSettleMs = 700;

static atomic_int s_state = PLUS_AUDIO_NOT_READY;
static atomic_bool s_worker_started = false;
static atomic_bool s_worker_done = false;
static atomic_int s_volume = 80;

static i2s_chan_handle_t s_tx = NULL;
static i2s_chan_handle_t s_rx = NULL;
static bool s_i2s_ok = false;

/* ---------------------------------------------------------------- UART ---- */

static bool uart_open(void) {
    uart_config_t cfg = {
        .baud_rate = AUDIO_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(AUDIO_UART, 2048, 0, 0, NULL, 0) != ESP_OK) {
        return false;
    }
    if (uart_param_config(AUDIO_UART, &cfg) != ESP_OK) {
        return false;
    }
    if (uart_set_pin(AUDIO_UART, BT_AUDIO_TX_PIN, BT_AUDIO_RX_PIN, UART_PIN_NO_CHANGE,
                     UART_PIN_NO_CHANGE) != ESP_OK) {
        return false;
    }
    return true;
}

static void uart_drain(void) {
    uint8_t scratch[64];
    while (uart_read_bytes(AUDIO_UART, scratch, sizeof(scratch), 0) > 0) {
    }
}

static bool uart_send(const char* text) {
    const int n = uart_write_bytes(AUDIO_UART, text, strlen(text));
    return n == (int)strlen(text);
}

/* Collects reply lines for `window_ms` and reports whether any line contains
 * `want`; the vendor accepts "SET MODE 1" followed by end-of-line or a space
 * because the module appends an echo of the command. */
static bool uart_expect(const char* want, int window_ms, bool* saw_error) {
    char line[128];
    size_t len = 0;
    bool overflow = false;
    bool found = false;
    if (saw_error) *saw_error = false;
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(window_ms);
    while ((int32_t)(deadline - xTaskGetTickCount()) > 0) {
        uint8_t c = 0;
        const int n = uart_read_bytes(AUDIO_UART, &c, 1, pdMS_TO_TICKS(20));
        if (n != 1) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            line[len] = '\0';
            if (!overflow) {
                if (want != NULL && strstr(line, want) != NULL) found = true;
                if (saw_error && (strstr(line, "ERROR") != NULL || strstr(line, "FAIL") != NULL)) {
                    *saw_error = true;
                }
            }
            len = 0;
            overflow = false;
        } else if (c >= 32 && c < 127) {
            if (len + 1 < sizeof(line)) {
                line[len++] = (char)c;
            } else {
                overflow = true;
            }
        }
    }
    return found;
}

static bool apply_mode(void) {
    uart_drain();
    if (!uart_send("AT+RX=2\r\n")) return false;
    vTaskDelay(pdMS_TO_TICKS(700));
    bool error = false;
    (void)uart_expect(NULL, 50, &error);
    if (error) {
        ESP_LOGW(TAG, "AT+RX=2 answered ERROR");
        return false;
    }
    uart_drain();
    if (!uart_send("AT+MODE=1\r\n")) return false;
    return uart_expect("SET MODE 1", kAckTimeoutMs, NULL);
}

static bool i2s_ensure(void);  /* defined below; the worker initialises it */

static void mode_worker(void* arg) {
    (void)arg;
    epd_board_metalio_eink4_plus_pa_set(false);

    /* The rail is already on (BSP default); the reset gives the module a known
     * state and takes ~1.5 s, so it runs once per power cycle, not per retry. */
    bool powered = epd_board_metalio_eink4_plus_bt_power_reset() == ESP_OK;
    if (!powered) {
        ESP_LOGE(TAG, "BT power reset failed");
        atomic_store(&s_state, PLUS_AUDIO_FAILED);
        atomic_store(&s_worker_done, true);
        vTaskDelete(NULL);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(kBootSettleMs));

    bool ok = false;
    for (int attempt = 0; attempt <= kRetries; ++attempt) {
        if (apply_mode()) {
            ok = true;
            break;
        }
        ESP_LOGW(TAG, "audio mode init failed (attempt %d/%d)", attempt + 1, kRetries + 1);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (ok) {
        /* Create/enable the I2S channels here, not on the caller: driver init
         * needs ~4 KiB of stack and the bench console task is only 12 KiB. */
        ok = i2s_ensure();
        if (!ok) ESP_LOGE(TAG, "I2S init failed after mode 1");
    }
    atomic_store(&s_state, ok ? PLUS_AUDIO_READY : PLUS_AUDIO_FAILED);
    atomic_store(&s_worker_done, true);
    if (ok) {
        ESP_LOGI(TAG, "BH1098 mode 1 ready (%d Hz, I2S slave)", kSampleRate);
    } else {
        ESP_LOGE(TAG, "audio unavailable after initialization");
    }
    vTaskDelete(NULL);
}

esp_err_t plus_audio_init(void) {
    // The BH1098 power reset writes the shared TCA9555 ports; running it while
    // display.begin() powers the EPD PMIC made the TPS probe fail ("rails off")
    // and the first boot frame scanned unpowered. Refuse early calls and let the
    // shell start this once the boot frame is on the panel.
    if (esp_timer_get_time() < 9000LL * 1000) {
        return ESP_OK;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_worker_started, &expected, true)) {
        return ESP_OK;
    }
    atomic_store(&s_state, PLUS_AUDIO_INITIALIZING);
    atomic_store(&s_worker_done, false);
    if (!uart_open()) {
        ESP_LOGE(TAG, "audio UART init failed");
        atomic_store(&s_state, PLUS_AUDIO_FAILED);
        atomic_store(&s_worker_done, true);
        return ESP_FAIL;
    }
    /* Internal RAM stack: this worker never touches internal flash, but keeping
     * it out of PSRAM matches the rest of the port's short-lived workers. */
    if (xTaskCreate(mode_worker, "plus-audio", 8192, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "audio worker creation failed");
        atomic_store(&s_state, PLUS_AUDIO_FAILED);
        atomic_store(&s_worker_done, true);
        return ESP_FAIL;
    }
    return ESP_OK;
}

plus_audio_state_t plus_audio_state(void) {
    return (plus_audio_state_t)atomic_load(&s_state);
}

esp_err_t plus_audio_retry(void) {
    /* The worker is one-shot: a failed attempt (e.g. I2S DMA refused while a
     * Wi-Fi scan holds internal DMA) would otherwise leave audio dead for the
     * whole power cycle. Only a finished, failed attempt may be restarted; an
     * in-flight handshake must not be duplicated. */
    const plus_audio_state_t st = plus_audio_state();
    if (st == PLUS_AUDIO_INITIALIZING || st == PLUS_AUDIO_READY) return ESP_OK;
    if (st != PLUS_AUDIO_FAILED || !atomic_load(&s_worker_done)) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_worker_done, false);
    atomic_store(&s_state, PLUS_AUDIO_NOT_READY);
    atomic_store(&s_worker_started, false);
    return plus_audio_init();
}

bool plus_audio_mode_ready(void) {
    return plus_audio_state() == PLUS_AUDIO_READY;
}

bool plus_audio_wait_ready(int timeout_ms) {
    if (plus_audio_mode_ready()) return true;
    if (plus_audio_state() == PLUS_AUDIO_FAILED && atomic_load(&s_worker_done)) {
        return false;
    }
    plus_audio_init();
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms > 0 ? timeout_ms : 0);
    while (!plus_audio_mode_ready()) {
        if (atomic_load(&s_worker_done) && plus_audio_state() == PLUS_AUDIO_FAILED) {
            return false;
        }
        if ((int32_t)(deadline - xTaskGetTickCount()) <= 0) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return true;
}

esp_err_t plus_audio_pa(bool on) {
    return epd_board_metalio_eink4_plus_pa_set(on);
}

/* --------------------------------------------------------------- I2S ------ */

static bool i2s_ensure(void) {
    if (s_i2s_ok) return true;
    i2s_chan_config_t chan_cfg = {
        .id = AUDIO_I2S_PORT,
        .role = I2S_ROLE_SLAVE,
        .dma_desc_num = AUDIO_DMA_DESC_NUM,
        .dma_frame_num = AUDIO_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .allow_pd = false,
        .intr_priority = 0,
        .tx_destination = I2S_DESTINATION_DMA,
        .rx_destination = I2S_DESTINATION_DMA,
    };
    if (i2s_new_channel(&chan_cfg, &s_tx, &s_rx) != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel creation failed");
        return false;
    }
    i2s_std_config_t std_cfg = {0};
    std_cfg.clk_cfg.sample_rate_hz = kSampleRate;
    std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_DEFAULT;
#if SOC_I2S_HW_VERSION_2
    std_cfg.clk_cfg.ext_clk_freq_hz = 0;
#endif
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.ws_pol = false;
    std_cfg.slot_cfg.bit_shift = true;
#if SOC_I2S_HW_VERSION_2
    std_cfg.slot_cfg.left_align = true;
    std_cfg.slot_cfg.big_endian = false;
    std_cfg.slot_cfg.bit_order_lsb = false;
#endif
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = AUDIO_I2S_BCLK;
    std_cfg.gpio_cfg.ws = AUDIO_I2S_WS;
    std_cfg.gpio_cfg.dout = AUDIO_I2S_DOUT;
    std_cfg.gpio_cfg.din = AUDIO_I2S_DIN;

    esp_err_t err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_enable(s_tx);
    if (err == ESP_OK) err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S init/enable failed: %s", esp_err_to_name(err));
        if (s_tx) {
            i2s_del_channel(s_tx);
            s_tx = NULL;
        }
        if (s_rx) {
            i2s_del_channel(s_rx);
            s_rx = NULL;
        }
        return false;
    }
    s_i2s_ok = true;
    return true;
}

static int32_t volume_factor(void) {
    const int v = atomic_load(&s_volume);
    const int pct = v < 0 ? 0 : (v > 100 ? 100 : v);
    /* Vendor: (volume/100)^2 * 65536, applied in the 32-bit domain. */
    return (int32_t)((int64_t)pct * pct * 65536 / 10000);
}

int plus_audio_write_pcm(const int16_t* mono, int samples) {
    if (mono == NULL || samples <= 0) return -1;
    if (!plus_audio_wait_ready(5000) || !i2s_ensure()) return -1;

    int16_t block[128];
    int32_t out[2 * 128];
    const int32_t gain = volume_factor();
    int written = 0;
    while (written < samples) {
        int n = samples - written;
        if (n > (int)(sizeof(block) / sizeof(block[0]))) n = (int)(sizeof(block) / sizeof(block[0]));
        memcpy(block, mono + written, (size_t)n * sizeof(int16_t));
        for (int i = 0; i < n; ++i) {
            int64_t v = (int64_t)block[i] * gain;
            if (v > INT32_MAX) v = INT32_MAX;
            if (v < INT32_MIN) v = INT32_MIN;
            out[2 * i] = (int32_t)v;
            out[2 * i + 1] = (int32_t)v;
        }
        size_t bytes = 0;
        const esp_err_t err = i2s_channel_write(s_tx, out, (size_t)n * 2 * sizeof(int32_t), &bytes,
                                                pdMS_TO_TICKS(250));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "I2S write: %s", esp_err_to_name(err));
            break;
        }
        written += (int)(bytes / (2 * sizeof(int32_t)));
    }
    return written;
}

int plus_audio_read_mic(int16_t* interleaved, int frames) {
    if (interleaved == NULL || frames <= 0) return -1;
    if (!plus_audio_wait_ready(5000) || !i2s_ensure()) return -1;
    int32_t slot[2 * 256];
    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > 256) n = 256;
        size_t bytes = 0;
        const esp_err_t err =
            i2s_channel_read(s_rx, slot, (size_t)n * 2 * sizeof(int32_t), &bytes, pdMS_TO_TICKS(250));
        if (err != ESP_OK) break;
        const int got = (int)(bytes / (2 * sizeof(int32_t))); /* stereo frames */
        /* Vendor: 32-bit slot -> int16 with >>12. */
        for (int i = 0; i < got * 2; ++i) {
            int32_t v = slot[i] >> 12;
            if (v > INT16_MAX) v = INT16_MAX;
            if (v < -INT16_MAX) v = -INT16_MAX;
            interleaved[(size_t)done * 2 + (size_t)i] = (int16_t)v;
        }
        done += got;
        if (got < n) break;
    }
    return done;
}

int plus_audio_sample_rate(void) { return kSampleRate; }

void plus_audio_set_volume(int percent) {
    atomic_store(&s_volume, percent < 0 ? 0 : (percent > 100 ? 100 : percent));
}

void plus_audio_shutdown(void) {
    if (s_i2s_ok) {
        if (s_tx) i2s_channel_disable(s_tx);
        if (s_rx) i2s_channel_disable(s_rx);
    }
    plus_audio_pa(false);
    atomic_store(&s_state, PLUS_AUDIO_NOT_READY);
    atomic_store(&s_worker_started, false);
    atomic_store(&s_worker_done, false);
}
