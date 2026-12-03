// MOBI / AZW3 -> EPUB converter plugin.
//
// The host owns the input and output files; this module only parses bytes and
// writes one sequential EPUB. No libc, no paths, no other files.

#include <stdint.h>

#include "cpyos_plugin_api.h"
#include "kindle.h"

typedef struct PluginState {
  const CpyosPluginApi* api;
  int32_t percent;
  uint32_t last_draw_ms;
  int failed;
} PluginState;

static void draw_progress(PluginState* st) {
  const CpyosPluginApi* api = st->api;
  char percent[8];
  ktl_u32_to_dec(percent, (uint32_t)st->percent);
  api->clear(0);
  const char* title = cpyos_plugin_text(api, CPYOS_TEXT_CONVERTING);
  if (title[0] == '\0') title = "Converting";
  api->draw_text(24, 24, CPYOS_FONT_TITLE, api->source_name(), 1);
  api->draw_text(24, api->height - 72, CPYOS_FONT_SMALL, title, 1);
  api->draw_text(api->width - 80, api->height - 72, CPYOS_FONT_SMALL, percent, 1);
  const int32_t bar_x = 24;
  const int32_t bar_y = api->height / 2;
  const int32_t bar_w = api->width - 48;
  const int32_t bar_h = 18;
  api->fill_rect(bar_x, bar_y, bar_w, bar_h, 0);
  api->fill_rect(bar_x, bar_y, 2, bar_h, 1);
  api->fill_rect(bar_x + bar_w - 2, bar_y, 2, bar_h, 1);
  api->fill_rect(bar_x, bar_y, 2, bar_h, 1);
  api->fill_rect(bar_x, bar_y + bar_h - 2, bar_w, 2, 1);
  const int32_t fill = (bar_w - 6) * st->percent / 100;
  if (fill > 0) api->fill_rect(bar_x + 3, bar_y + 3, fill, bar_h - 6, 1);
  api->present();
}

static void draw_error(PluginState* st) {
  const CpyosPluginApi* api = st->api;
  api->clear(0);
  const char* title = cpyos_plugin_text(api, CPYOS_TEXT_CONVERT_FAILED);
  if (title[0] == '\0') title = "Conversion failed";
  api->draw_text(24, 32, CPYOS_FONT_TITLE, title, 1);
  api->draw_text(24, 80, CPYOS_FONT_SMALL, api->source_name(), 1);
  api->present();
}

static void progress_cb(void* opaque, int32_t percent) {
  PluginState* st = (PluginState*)opaque;
  st->percent = percent;
  const uint32_t now = st->api->now_ms();
  if (percent >= 100 || now - st->last_draw_ms > 250) {
    st->last_draw_ms = now;
    draw_progress(st);
  }
}

static int32_t read_cb(void* opaque, uint64_t offset, void* buffer, int32_t capacity) {
  PluginState* st = (PluginState*)opaque;
  return st->api->source_read(offset, buffer, capacity);
}
static int32_t write_cb(void* opaque, const void* data, int32_t length) {
  PluginState* st = (PluginState*)opaque;
  /* output_write() reports a status code (CPYOS_PLUGIN_OK == 0), not the byte
   * count that KtlIo expects. Passing the 0 through made every conversion fail
   * at the first 32 KB flush on hardware while the host harness (which returns
   * fwrite's count) passed. */
  if (length <= 0) return -1;
  return st->api->output_write(data, length) == CPYOS_PLUGIN_OK ? length : -1;
}
static void* alloc_cb(void* opaque, uint32_t bytes) {
  PluginState* st = (PluginState*)opaque;
  return st->api->alloc(bytes);
}
static void release_cb(void* opaque, void* pointer) {
  PluginState* st = (PluginState*)opaque;
  st->api->release(pointer);
}
static int cancelled_cb(void* opaque) {
  PluginState* st = (PluginState*)opaque;
  return st->api->exit_requested();
}
static void log_cb(void* opaque, const char* message) {
  PluginState* st = (PluginState*)opaque;
  st->api->log(message);
}

static void wait_short(const CpyosPluginApi* api, uint32_t ms) {
  const uint32_t start = api->now_ms();
  while (!api->exit_requested() && api->now_ms() - start < ms) api->delay_ms(20);
}

int app_main(int argc, char** argv) {
  if (argc < 1 || argv == 0 || argv[0] == 0) return 1;
  const CpyosPluginApi* api = (const CpyosPluginApi*)argv[0];
  if (api->api_version != CPYOS_PLUGIN_API_VERSION) return 2;
  PluginState st;
  st.api = api;
  st.percent = 0;
  st.last_draw_ms = 0;
  st.failed = 0;

  if (!CPYOS_HAS_FIELD(api, output_finish) || !CPYOS_HAS_FIELD(api, source_read) ||
      (cpyos_plugin_capabilities(api) & (CPYOS_CAP_CONVERT_SOURCE | CPYOS_CAP_CONVERT_OUTPUT)) !=
          (CPYOS_CAP_CONVERT_SOURCE | CPYOS_CAP_CONVERT_OUTPUT)) {
    api->clear(0);
    api->draw_text(24, 32, CPYOS_FONT_TITLE, "Update firmware", 1);
    api->draw_text(24, 80, CPYOS_FONT_SMALL, "This plugin needs format-plugin support.", 1);
    api->present();
    wait_short(api, 4000);
    return 3;
  }

  st.percent = 0;
  draw_progress(&st);

  KtlCtx ctx;
  ktl_memset(&ctx, 0, sizeof(ctx));
  ctx.io.opaque = &st;
  ctx.io.size = api->source_size();
  ctx.io.read = read_cb;
  ctx.io.write = write_cb;
  ctx.io.alloc = alloc_cb;
  ctx.io.release = release_cb;
  ctx.io.cancelled = cancelled_cb;
  ctx.io.progress = progress_cb;
  ctx.io.log = log_cb;
  /* Fall back to the source file name (without its extension) as the title. */
  const char* name = api->source_name();
  uint32_t used = 0;
  while (name[used] != '\0' && name[used] != '.' && used + 1 < sizeof(ctx.fallback_title)) {
    ctx.fallback_title[used] = name[used];
    ++used;
  }
  ctx.fallback_title[used] = '\0';

  KtlConvertResult result;
  const int rc = ktl_convert(&ctx, &result);
  if (rc == 0) {
    st.percent = 100;
    draw_progress(&st);
    if (api->output_finish(1) != CPYOS_PLUGIN_OK) {
      draw_error(&st);
      wait_short(api, 1500);
      return 4;
    }
    wait_short(api, 250);
    return 0;
  }

  api->output_finish(0);
  if (api->exit_requested()) {
    api->clear(0);
    api->draw_text(24, 32, CPYOS_FONT_TITLE, cpyos_plugin_text(api, CPYOS_TEXT_CANCELLED), 1);
    api->present();
    wait_short(api, 700);
    return 5;
  }
  if (rc == -2) {
    api->clear(0);
    const char* msg = cpyos_plugin_text(api, CPYOS_TEXT_UNSUPPORTED_FILE);
    if (msg[0] == '\0') msg = "Unsupported or DRM-protected file";
    api->draw_text(24, 32, CPYOS_FONT_TITLE, msg, 1);
    api->present();
    wait_short(api, 2500);
    return 6;
  }
  draw_error(&st);
  wait_short(api, 1800);
  return 4;
}