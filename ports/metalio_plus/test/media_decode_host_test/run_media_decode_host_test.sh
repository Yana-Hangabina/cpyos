#!/usr/bin/env bash
# Host test for the Plus media decoders. It compiles the real
# plus_media_decoder.cpp with stubs for ESP heap/log and a tiny libopus stand-in
# (enough to exercise the OGG page/packet plumbing), then decodes generated
# WAV/MP3/OGG files. It does NOT prove the hardware I2S path or real Opus audio.
set -euo pipefail

if ! command -v ffmpeg >/dev/null 2>&1; then
  echo "SKIP: ffmpeg is required to generate the decoder fixtures"
  exit 0
fi

here="$(cd "$(dirname "$0")" && pwd)"
port="$(cd "$here/../.." && pwd)"
out="${TMPDIR:-/tmp}/cpyos_media_decode_test"
rm -rf "$out"
mkdir -p "$out"

ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=440:duration=1:sample_rate=16000" \
  -ac 1 -c:a pcm_s16le "$out/sine16.wav"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=440:duration=1:sample_rate=44100" \
  -ac 2 -c:a pcm_s16le "$out/sine44.wav"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=440:duration=1:sample_rate=8000" \
  -ac 1 -c:a pcm_u8 "$out/sine8.wav"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=440:duration=1:sample_rate=44100" \
  -ac 2 -c:a libmp3lame -b:a 64k "$out/sine.mp3"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=440:duration=1:sample_rate=48000" \
  -ac 1 -c:a libopus -b:a 32k "$out/sine.ogg"

"${CXX:-g++}" -std=c++20 -O1 -Wall -Wextra \
  -I "$here/stubs" \
  -I "$port/components/cpyos_media/include" \
  -I "$port/components/cpyos_media/third_party" \
  "$here/media_decode_host_test.cpp" \
  "$port/components/cpyos_media/plus_media_decoder.cpp" \
  -o "$out/media_decode_host_test"

"$out/media_decode_host_test" \
  "$out/sine16.wav" "$out/sine44.wav" "$out/sine8.wav" "$out/sine.mp3" "$out/sine.ogg"