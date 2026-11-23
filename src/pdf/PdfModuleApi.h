#pragma once

#include <cstdint>

// The PDF engine lives in the dedicated `pdfmod` partition and is executed in
// place (XIP).  The app and the engine are linked together: the module uses
// the app's HalStorage/logging/libc symbols by absolute address, so the
// firmware build and the module image must be produced from the same tree and
// firmware ELF.  This header is compiled by both sides; it must stay free of
// Arduino/ESP headers.
//
// Layout of the partition:
//   0x00000  PdfModuleHeader
//   0x10000  code image (ELF .text + .rodata, linked at kCodeVaddr)
//   ...      data image (ELF .data, copied to kDataVaddr at load time)
// The module's .bss is zeroed by the loader at kDataVaddr + bssOffset.

constexpr uint32_t kPdfModuleMagic = 0x31504d43u;  // "CPM1" little-endian
constexpr uint32_t kPdfModuleVersion = 1;
// ABI 2 adds the password-aware open and the password state accessors.  The
// appTag check catches a stale module built from a different app; the ABI bump
// additionally rejects an older module whose ops table has a different layout.
//
// ABI 3 appends `set_paragraph_split`.  New ops go at the END, and the app
// zero-initialises the table (PdfModuleRuntime's `g_ops{}`) and null-checks every
// optional pointer, so a module that predates a trailing field simply leaves it
// null instead of being mis-called.  The bump is belt-and-braces on top of that:
// the loader compares `abi` in the image header AND in the filled table, so a
// stale engine is refused with a message rather than silently keeping the old
// paragraphing behaviour.
constexpr uint32_t kPdfModuleAbiVersion = 3;
constexpr uint32_t kPdfModuleHeaderBytes = 0x10000;
#if defined(CROSSPOINT_PDF_XIP_SD)
// S31 (Metalio E-Plus): the engine image lives on the SD card and is copied
// into PSRAM, so all three windows are arbitrary slots inside the
// 0x50000000..0x54000000 external-RAM window.  They sit above the app's static
// ext_ram and the PSRAM heap; the loader maps fresh physical pages there.
constexpr uint32_t kPdfModuleCodeVaddr = 0x53800000;
constexpr uint32_t kPdfModuleRodataVaddr = 0x53A00000;
constexpr uint32_t kPdfModuleDataVaddr = 0x53B00000;
#else
constexpr uint32_t kPdfModuleCodeVaddr = 0x42D30000;
constexpr uint32_t kPdfModuleRodataVaddr = 0x3DF00000;
// The mutable window lives high in the external-RAM VA space.  The allocator
// behind esp_mmu_map hands out the first free page range, and that range moved
// when the app image changed; a module linked at a fixed address cannot follow
// it.  ~14 MB in is well past the app's static ext_ram and the PSRAM heap, and
// is mapped raw by the loader.
constexpr uint32_t kPdfModuleDataVaddr = 0x3D800000;
#endif
constexpr uint32_t kPdfModuleDataBssGap = 0x20000;
constexpr const char* kPdfModulePartition = "pdfmod";

struct PdfModuleHeader {
  uint32_t magic;
  uint16_t version;
  uint16_t abi;
  uint32_t headerBytes;
  uint32_t codeOffset;
  uint32_t entryOffset;
  uint32_t codeSize;
  uint32_t codeCrc32;
  uint32_t rodataOffset;
  uint32_t rodataSize;
  uint32_t rodataCrc32;
  uint32_t dataOffset;
  uint32_t dataSize;
  uint32_t dataCrc32;
  uint32_t bssSize;
  uint32_t reserved;
  char appTag[32];
};

struct PdfModuleOps {
  uint32_t abi;
  uint32_t structSize;
  void* (*open)(const char* path, const char* password);
  void (*close)(void* handle);
  int (*needs_password)(void* handle);
  int (*wrong_password)(void* handle);
  int (*page_count)(void* handle);
  int (*page_has_text)(void* handle, int page);
  int (*extract_text)(void* handle, int page, char* out, int cap, int* hasImages);
  int (*outline_count)(void* handle);
  int (*outline_at)(void* handle, int index, char* title, int cap, int* page);
  int (*render_bmp)(void* handle, int page, const char* bmpPath, int width, int height, int cover);
  int (*write_blank)(void* handle, const char* bmpPath, int width, int height);
  void (*trim)(void* handle);
  int (*ensure_tile)(void* handle, int width);
  void (*set_display_list)(void* handle, int enabled);
  // ABI 3, last: lets the reader's typography option reach the extractor, which
  // is where a MuPDF block can be split back into the paragraphs it fused.
  void (*set_paragraph_split)(void* handle, int enabled);
};

extern "C" int pdfmod_entry(PdfModuleOps* ops);
