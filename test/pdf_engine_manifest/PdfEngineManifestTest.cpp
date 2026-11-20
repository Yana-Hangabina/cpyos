// Host regression for pdf_engine::parseRelease / isForRunningImage.  Pure text,
// ASan/UBSan.  One mutation run (disable the https-only check) must go red,
// proving the TLS rule is load-bearing.
#include "pdf/PdfEngineManifest.h"

#include <cstdio>
#include <string>

namespace {

int failures = 0;
int checks = 0;
void check(bool cond, const char* what) {
  ++checks;
  if (!cond) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

using pdf_engine::Release;
using pdf_engine::parseRelease;
using pdf_engine::isForRunningImage;

std::string hex64(char fill) { return std::string(64, fill); }

void testValid() {
  const std::string line = "https://example.com/pdfmod-0.3.0.bin\t1863304\t" + hex64('a') + "\t" + hex64('b') + "\n";
  Release r;
  check(parseRelease(line, r), "valid line parses");
  check(r.url == "https://example.com/pdfmod-0.3.0.bin", "url kept");
  check(r.size == 1863304u, "size parsed");
  check(r.sha256[0] == 0xaa && r.sha256[31] == 0xaa, "sha256 decoded");
  check(r.appTag[0] == 0xbb, "appTag decoded");
}

void testRejects() {
  Release r;
  const std::string sha = hex64('a');
  const std::string tag = hex64('b');
  check(!parseRelease("http://x/y\t1000\t" + sha + "\t" + tag, r), "http rejected (TLS only)");
  check(!parseRelease("https://x/y\t1000\t" + sha, r), "too few fields rejected");
  check(!parseRelease("https://x/y\t1000\t" + sha + "\t" + tag + "\textra", r), "too many fields rejected");
  check(!parseRelease("https://x/y\t100\t" + sha + "\t" + tag, r), "undersize rejected");
  check(!parseRelease("https://x/y\t99999999999\t" + sha + "\t" + tag, r), "oversize rejected");
  check(!parseRelease("https://x/y\t1000\t" + hex64('a').substr(0, 62) + "\t" + tag, r), "short sha rejected");
  check(!parseRelease("https://x/y\t1000\t" + hex64('z') + "\t" + tag, r), "non-hex sha rejected");
  check(!parseRelease("https://x y\t1000\t" + sha + "\t" + tag, r), "space in url rejected");
  check(!parseRelease("\t1000\t" + sha + "\t" + tag, r), "empty url rejected");
  // Leading whitespace tolerated, trailing CRLF tolerated.
  check(parseRelease("  https://x/y\t1000\t" + sha + "\t" + tag + "\r\n", r), "whitespace/CRLF tolerated");
}

void testRunningImageMatch() {
  const std::string sha = hex64('a');
  const std::string tag = hex64('b');  // -> 0xbb bytes
  Release r;
  parseRelease("https://x/y\t1000\t" + sha + "\t" + tag, r);
  std::array<uint8_t, 32> running{};
  running.fill(0xbb);
  check(isForRunningImage(r, running), "matching appTag accepted");
  running[0] = 0x00;
  check(!isForRunningImage(r, running), "differing appTag rejected");
}

void testHexRoundtrip() {
  std::array<uint8_t, 32> bytes{};
  for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i * 7);
  const std::string hex = pdf_engine::hex32Lower(bytes);
  std::array<uint8_t, 32> back{};
  check(hex.size() == 64, "hex32Lower length");
  check(pdf_engine::parseHex32(hex, back) && back == bytes, "hex roundtrip");
}

}  // namespace

int main() {
  testValid();
  testRejects();
  testRunningImageMatch();
  testHexRoundtrip();
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
