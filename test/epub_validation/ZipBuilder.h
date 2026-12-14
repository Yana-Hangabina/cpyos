#pragma once

// Minimal ZIP writer for the host tests. Real converters hand back both stored
// and deflated entries, so the builder can produce either; CRC and both sizes
// are filled in so the central directory is genuinely well formed.

#include <zlib.h>

#include <cstdint>
#include <string>
#include <vector>

namespace zipbuild {

struct Entry {
  std::string name;
  std::string content;
  bool deflate = true;
};

inline void put16(std::vector<uint8_t>& out, const uint16_t value) {
  out.push_back(static_cast<uint8_t>(value & 0xFF));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

inline void put32(std::vector<uint8_t>& out, const uint32_t value) {
  put16(out, static_cast<uint16_t>(value & 0xFFFF));
  put16(out, static_cast<uint16_t>((value >> 16) & 0xFFFF));
}

inline void putBytes(std::vector<uint8_t>& out, const std::string& text) {
  out.insert(out.end(), text.begin(), text.end());
}

inline std::vector<uint8_t> rawDeflate(const std::string& input) {
  z_stream stream{};
  if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
  std::vector<uint8_t> out(static_cast<size_t>(compressBound(input.size())) + 16);
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = out.data();
  stream.avail_out = static_cast<uInt>(out.size());
  const int rc = deflate(&stream, Z_FINISH);
  deflateEnd(&stream);
  if (rc != Z_STREAM_END) return {};
  out.resize(stream.total_out);
  return out;
}

inline std::vector<uint8_t> build(const std::vector<Entry>& entries, const std::string& comment = std::string()) {
  struct Record {
    uint32_t offset = 0;
    uint32_t crc = 0;
    uint32_t compressed = 0;
    uint32_t uncompressed = 0;
    uint16_t method = 0;
  };
  std::vector<uint8_t> out;
  std::vector<Record> records;
  records.reserve(entries.size());

  for (const Entry& entry : entries) {
    Record record;
    record.offset = static_cast<uint32_t>(out.size());
    record.crc = static_cast<uint32_t>(
        crc32(0, reinterpret_cast<const Bytef*>(entry.content.data()), static_cast<uInt>(entry.content.size())));
    record.uncompressed = static_cast<uint32_t>(entry.content.size());
    std::vector<uint8_t> payload;
    if (entry.deflate) {
      payload = rawDeflate(entry.content);
      record.method = 8;
    } else {
      payload.assign(entry.content.begin(), entry.content.end());
      record.method = 0;
    }
    record.compressed = static_cast<uint32_t>(payload.size());

    put32(out, 0x04034b50);
    put16(out, 20);
    put16(out, 0);
    put16(out, record.method);
    put16(out, 0);
    put16(out, 0);
    put32(out, record.crc);
    put32(out, record.compressed);
    put32(out, record.uncompressed);
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);
    putBytes(out, entry.name);
    out.insert(out.end(), payload.begin(), payload.end());
    records.push_back(record);
  }

  const uint32_t centralOffset = static_cast<uint32_t>(out.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    const Entry& entry = entries[i];
    const Record& record = records[i];
    put32(out, 0x02014b50);
    put16(out, 20);
    put16(out, 20);
    put16(out, 0);
    put16(out, record.method);
    put16(out, 0);
    put16(out, 0);
    put32(out, record.crc);
    put32(out, record.compressed);
    put32(out, record.uncompressed);
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, record.offset);
    putBytes(out, entry.name);
  }
  const uint32_t centralSize = static_cast<uint32_t>(out.size()) - centralOffset;

  put32(out, 0x06054b50);
  put16(out, 0);
  put16(out, 0);
  put16(out, static_cast<uint16_t>(entries.size()));
  put16(out, static_cast<uint16_t>(entries.size()));
  put32(out, centralSize);
  put32(out, centralOffset);
  put16(out, static_cast<uint16_t>(comment.size()));
  putBytes(out, comment);
  return out;
}

inline std::string containerXml(const std::string& packagePath) {
  return "<?xml version=\"1.0\"?>\n"
         "<container version=\"1.0\" "
         "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
         "  <rootfiles>\n"
         "    <rootfile full-path=\"" +
         packagePath +
         "\" media-type=\"application/oebps-package+xml\"/>\n"
         "  </rootfiles>\n"
         "</container>\n";
}

// `manifestPadding` lets a test push the <spine> past an arbitrary prefix, which
// is how a large real book looks.
// `prefix` is the qualified-name prefix including the colon ("opf:"), so the
// fixture can reproduce the namespace-prefixed OPF some converters emit.
inline std::string opf(const int itemrefCount = 1, const size_t manifestPadding = 0,
                       const std::string& prefix = std::string()) {
  std::string open = "<" + prefix + "package xmlns=\"http://www.idpf.org/2007/opf\"";
  if (!prefix.empty()) {
    open += " xmlns:" + prefix.substr(0, prefix.size() - 1) + "=\"http://www.idpf.org/2007/opf\"";
  }
  open += " version=\"2.0\" unique-identifier=\"id\">\n";
  std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n" + open +
                    "  <" + prefix + "metadata><dc:title xmlns:dc=\"http://purl.org/dc/elements/1.1/\">t</dc:title></" +
                    prefix + "metadata>\n" +
                    "  <" + prefix + "manifest>\n";
  for (size_t i = 0; i < manifestPadding; i += 40) {
    xml += "    <" + prefix + "item id=\"pad" + std::to_string(i) +
           "\" href=\"pad.xhtml\" media-type=\"application/xhtml+xml\"/>\n";
  }
  xml += "  </" + prefix + "manifest>\n";
  xml += "  <" + prefix + "spine>\n";
  for (int i = 0; i < itemrefCount; ++i) {
    xml += "    <" + prefix + "itemref idref=\"c" + std::to_string(i) + "\"/>\n";
  }
  xml += "  </" + prefix + "spine>\n</" + prefix + "package>\n";
  return xml;
}

}  // namespace zipbuild