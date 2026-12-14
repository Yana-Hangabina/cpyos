#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kindle.h"

typedef struct {
  FILE* in;
  FILE* out;
  uint64_t size;
} HostIo;

/* The device source_read() may return short reads (sector-sized is typical).
 * --short caps every read at 512 bytes so the gate catches code that demands
 * one full-length read. */
static int short_reads = 0;

static int32_t host_read(void* opaque, uint64_t offset, void* buffer, int32_t capacity) {
  HostIo* io = (HostIo*)opaque;
  if (short_reads && capacity > 512) capacity = 512;
  if (fseek(io->in, (long)offset, SEEK_SET) != 0) return -1;
  return (int32_t)fread(buffer, 1, (size_t)capacity, io->in);
}
static int32_t host_write(void* opaque, const void* data, int32_t length) {
  HostIo* io = (HostIo*)opaque;
  return fwrite(data, 1, (size_t)length, io->out) == (size_t)length ? length : -1;
}
static void* host_alloc(void* opaque, uint32_t bytes) { (void)opaque; return malloc(bytes); }
static void host_release(void* opaque, void* p) { (void)opaque; free(p); }
static int host_cancelled(void* opaque) { (void)opaque; return 0; }
static void host_progress(void* opaque, int32_t percent) {
  (void)opaque;
  fprintf(stderr, "\r%3d%%", percent);
  fflush(stderr);
}
static void host_log(void* opaque, const char* message) {
  (void)opaque;
  fprintf(stderr, "\n[log] %s\n", message);
}

int main(int argc, char** argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <input.mobi|input.azw3> <output.epub> [title] [--short]\n", argv[0]);
    return 2;
  }
  if (argc >= 5 && strcmp(argv[4], "--short") == 0) short_reads = 1;
  HostIo io;
  memset(&io, 0, sizeof(io));
  io.in = fopen(argv[1], "rb");
  if (!io.in) {
    perror("open input");
    return 2;
  }
  fseek(io.in, 0, SEEK_END);
  io.size = (uint64_t)ftell(io.in);
  fseek(io.in, 0, SEEK_SET);
  io.out = fopen(argv[2], "wb");
  if (!io.out) {
    perror("open output");
    fclose(io.in);
    return 2;
  }

  KtlCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.io.opaque = &io;
  ctx.io.size = io.size;
  ctx.io.read = host_read;
  ctx.io.write = host_write;
  ctx.io.alloc = host_alloc;
  ctx.io.release = host_release;
  ctx.io.cancelled = host_cancelled;
  ctx.io.progress = host_progress;
  ctx.io.log = host_log;
  if (argc >= 4) strncpy(ctx.fallback_title, argv[3], sizeof(ctx.fallback_title) - 1);

  KtlConvertResult result;
  const int rc = ktl_convert(&ctx, &result);
  fclose(io.in);
  fclose(io.out);
  fprintf(stderr, "\nrc=%d kf8=%d chapters=%u resources=%u raw=%u\n", rc, result.kf8, result.chapters,
          result.resources, result.raw_size);
  return rc == 0 ? 0 : 1;
}