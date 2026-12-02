#pragma once

#include <cstddef>
#include <cstdint>

// S31 hardware JPEG decode, exposed to the shared book engine.
//
// The ESP32-S31 JPEG codec decodes one whole baseline frame into a plane. The
// policy that decides *whether* to use it is lib/JpegHybrid/JpegHybridPolicy.h
// (pure, host-tested); this header is only the machine edge. Both buffers must
// come from the codec's own allocator: jpeg_decoder_process() rejects an output
// buffer whose address and size are not cache/DMA aligned, and the bitstream is
// read by the 2D-DMA too.
//
// Failure is never fatal to the caller: every rejection leaves *outPlane null so
// the streaming software decoder can run unchanged.

namespace jpeg_hybrid {

// NULL when the PSRAM block cannot be had. `bytes` is rounded up by the driver;
// the caller only needs to know whether it got a buffer.
uint8_t* allocStreamBuffer(size_t bytes);
void freeStreamBuffer(uint8_t* buffer);

// Decodes a baseline JPEG into a gray plane: 1 byte per pixel, `paddedWidth`
// stride, `paddedWidth` x `paddedHeight` bytes, MCU-padded exactly as
// planeGeometry() computed it. A gray-source stream keeps the codec's own gray
// bytes; a color stream is decoded as RGB565 and reduced to luma in place.
// `timeoutMs` bounds one frame inside the driver, `outElapsedMs` (optional)
// reports what the frame actually cost so the budget can be tuned on hardware.
// Returns false, with *outPlane null, on any error, timeout or OOM.
bool decodeGrayPlane(const uint8_t* stream, uint32_t streamBytes, bool graySource, uint32_t paddedWidth,
                     uint32_t paddedHeight, uint32_t timeoutMs, uint8_t** outPlane, uint32_t* outElapsedMs);

void freePlane(uint8_t* plane);

}  // namespace jpeg_hybrid
