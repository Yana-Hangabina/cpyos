#include "plus_media_player.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <plus_audio.h>

#include "plus_media_decoder.h"

namespace plus_media {
namespace {

constexpr const char* kTag = "PLUS-MEDIA";
constexpr int kChunkFrames = 320; /* 20 ms at 16 kHz */
constexpr uint32_t kStackBytes = 32 * 1024;
constexpr uint32_t kNoSeek = 0xFFFFFFFFu;

std::atomic<State> s_state{State::Idle};
std::atomic<bool> s_stop{false};
std::atomic<bool> s_paused{false};
std::atomic<uint32_t> s_position{0};
std::atomic<uint32_t> s_total{0};
std::atomic<uint32_t> s_seekRequest{kNoSeek};
std::atomic<Codec> s_codec{Codec::Unknown};
std::atomic<uint32_t> s_rate{0};
std::atomic<uint8_t> s_channels{0};
std::atomic<int> s_volume{80};
std::atomic<bool> s_seekable{false};
std::atomic<TaskHandle_t> s_task{nullptr};
std::atomic<bool> s_running{false};

portMUX_TYPE s_metaMux = portMUX_INITIALIZER_UNLOCKED;
char s_path[512] = {};
char s_error[192] = {};

void setMeta(const char* path, const char* error) {
  taskENTER_CRITICAL(&s_metaMux);
  if (path != nullptr) {
    std::snprintf(s_path, sizeof(s_path), "%s", path);
  }
  if (error != nullptr) {
    std::snprintf(s_error, sizeof(s_error), "%s", error);
  }
  taskEXIT_CRITICAL(&s_metaMux);
}

void copyMeta(char* out, size_t cap, const char* src) {
  if (out == nullptr || cap == 0) return;
  taskENTER_CRITICAL(&s_metaMux);
  std::snprintf(out, cap, "%s", src);
  taskEXIT_CRITICAL(&s_metaMux);
}

void playerTask(void*) {
  char path[512];
  copyMeta(path, sizeof(path), s_path);

  char error[96] = {0};
  Decoder* decoder = openDecoder(path, error, sizeof(error));
  if (decoder == nullptr) {
    char msg[768];
    std::snprintf(msg, sizeof(msg), "%s: %s", error[0] != '\0' ? error : "cannot open", path);
    setMeta(nullptr, msg);
    s_state.store(State::Error);
    s_running.store(false);
    vTaskDelete(nullptr);
    return;
  }

  s_codec.store(decoder->info().codec);
  s_rate.store(decoder->info().sampleRate);
  s_channels.store(decoder->info().channels);
  plus_audio_set_volume(s_volume.load());

  esp_err_t err = plus_audio_media_open();
  if (err != ESP_OK) {
    (void)plus_audio_retry();
    err = plus_audio_media_open();
  }
  if (err != ESP_OK) {
    setMeta(nullptr, "audio output not ready");
    s_state.store(State::Error);
    delete decoder;
    s_running.store(false);
    vTaskDelete(nullptr);
    return;
  }

  s_total.store(decoder->totalFrames());
  s_seekable.store(decoder->seekable());
  s_state.store(State::Playing);
  ESP_LOGI(kTag, "play %s: %s %u Hz/%u ch, %u s", path,
          decoder->info().codec == Codec::Wav ? "WAV"
          : decoder->info().codec == Codec::Opus ? "OPUS"
                                                : "MP3",
          static_cast<unsigned>(decoder->info().sampleRate),
          static_cast<unsigned>(decoder->info().channels),
          static_cast<unsigned>(decoder->totalFrames() / 16000));

  int16_t pcm[kChunkFrames];
  bool errorOut = false;
  for (;;) {
    if (s_stop.load()) break;

    const uint32_t seek = s_seekRequest.exchange(kNoSeek);
    if (seek != kNoSeek) {
      if (decoder->seek(seek)) {
        plus_audio_media_flush();
        s_position.store(seek);
      }
    }

    if (s_paused.load()) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    const int frames = decoder->read(pcm, kChunkFrames);
    if (s_rate.load() == 0 && decoder->info().sampleRate != 0) {
      /* MP3 learns its rate from the first frame; WAV/Opus know it at open. */
      s_rate.store(decoder->info().sampleRate);
      s_channels.store(decoder->info().channels);
    }
    if (s_total.load() == 0 && decoder->totalFrames() != 0) {
      s_total.store(decoder->totalFrames());
    }
    if (frames < 0) {
      setMeta(nullptr, "decode failed");
      s_state.store(State::Error);
      errorOut = true;
      break;
    }
    if (frames == 0) {
      s_state.store(State::Ended);
      break;
    }

    int offset = 0;
    while (offset < frames && !s_stop.load()) {
      const int written = plus_audio_media_write(pcm + offset, frames - offset, 1000);
      if (written <= 0) {
        if (s_stop.load()) break;
        setMeta(nullptr, "audio output stalled");
        s_state.store(State::Error);
        errorOut = true;
        break;
      }
      offset += written;
      s_position.fetch_add(static_cast<uint32_t>(written));
    }
    if (errorOut) break;
  }

  /* A normal end lets the ring drain; an explicit stop or an error cuts the
   * queue so the speaker goes quiet now. */
  if (s_stop.load() || errorOut) plus_audio_media_flush();
  plus_audio_media_close();
  delete decoder;
  s_running.store(false);
  ESP_LOGI(kTag, "worker exit: state=%u", static_cast<unsigned>(s_state.load()));
  vTaskDelete(nullptr);
}

}  // namespace

bool play(const char* path, int volume) {
  if (path == nullptr || path[0] == '\0') return false;
  if (std::strlen(path) >= sizeof(s_path)) {
    /* setMeta() would truncate, and a truncated path fails as "not found" on a
     * file that exists. Say what actually happened. */
    if (s_running.load()) stop();
    char msg[768];
    std::snprintf(msg, sizeof(msg), "path too long: %s", path);
    setMeta(nullptr, msg);
    s_state.store(State::Error);
    return false;
  }
  if (s_running.load() || s_task.load() != nullptr) {
    stop();
    if (s_running.load()) {
      setMeta(nullptr, "previous session is still stopping");
      s_state.store(State::Error);
      return false;
    }
    s_task.store(nullptr);
  }

  setMeta(path, "");
  s_total.store(0);
  s_position.store(0);
  s_seekRequest.store(kNoSeek);
  s_codec.store(Codec::Unknown);
  s_rate.store(0);
  s_channels.store(0);
  s_seekable.store(false);
  s_paused.store(false);
  s_stop.store(false);
  s_volume.store(volume < 0 ? 0 : (volume > 100 ? 100 : volume));
  s_state.store(State::Loading);

  TaskHandle_t handle = nullptr;
  s_running.store(true);
  /* PSRAM stack: the worker only reads SD and decodes, and internal RAM is the
   * scarce pool once Wi-Fi is resident. It never writes internal flash. */
  const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
      playerTask, "plus-media", kStackBytes, nullptr, 5, &handle, 0,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    s_running.store(false);
    setMeta(nullptr, "no memory for the player task");
    s_state.store(State::Error);
    return false;
  }
  s_task.store(handle);
  return true;
}

void stop() {
  if (!s_running.load()) {
    s_task.store(nullptr);
    plus_audio_media_flush();
    plus_audio_media_close();
    s_state.store(State::Idle);
    return;
  }
  s_stop.store(true);
  s_paused.store(false);
  const uint32_t waitMs = s_state.load() == State::Loading ? 7000 : 3000;
  const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(waitMs);
  while (s_running.load() && static_cast<int32_t>(deadline - xTaskGetTickCount()) > 0) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (s_running.load()) ESP_LOGE(kTag, "worker did not stop in time; leaving it to exit");
  s_task.store(nullptr);
  plus_audio_media_flush();
  plus_audio_media_close();
  s_state.store(State::Idle);
}

void togglePause() {
  const State st = s_state.load();
  if (st == State::Playing) {
    s_paused.store(true);
    plus_audio_media_flush();
    s_state.store(State::Paused);
  } else if (st == State::Paused) {
    s_paused.store(false);
    s_state.store(State::Playing);
  }
}

void setPaused(bool paused) {
  if (paused) {
    if (s_state.load() == State::Playing) {
      s_paused.store(true);
      plus_audio_media_flush();
      s_state.store(State::Paused);
    }
  } else if (s_state.load() == State::Paused) {
    s_paused.store(false);
    s_state.store(State::Playing);
  }
}

bool paused() { return s_paused.load(); }
State state() { return s_state.load(); }

bool active() {
  const State st = s_state.load();
  return st == State::Loading || st == State::Playing || st == State::Paused;
}

uint32_t positionFrames() { return s_position.load(); }
uint32_t totalFrames() { return s_total.load(); }
uint32_t positionSeconds() { return s_position.load() / 16000; }
uint32_t durationSeconds() { return s_total.load() / 16000; }
Codec codec() { return s_codec.load(); }
uint32_t sampleRate() { return s_rate.load(); }
uint8_t channels() { return s_channels.load(); }

bool seekSeconds(uint32_t seconds) {
  if (!s_seekable.load()) return false;
  const State st = s_state.load();
  if (st != State::Playing && st != State::Paused) return false;
  const uint64_t frame = static_cast<uint64_t>(seconds) * 16000;
  if (frame > 0xFFFFFFFEull) return false;
  s_seekRequest.store(static_cast<uint32_t>(frame));
  return true;
}

bool seekable() { return s_seekable.load(); }

void lastError(char* out, size_t cap) { copyMeta(out, cap, s_error); }
void currentPath(char* out, size_t cap) { copyMeta(out, cap, s_path); }

void prepareForSleep() { stop(); }

}  // namespace plus_media