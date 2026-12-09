#!/usr/bin/env python3
"""Build a tiny DRM-free MOBI6 file for the converter host test."""
import struct, sys

def be16(v): return struct.pack('>H', v)
def be32(v): return struct.pack('>L', v)

def palmdoc_compress(data: bytes) -> bytes:
    # Literal-only PalmDOC stream: 9..127 are literals; 128..255 need a run.
    out = bytearray()
    i = 0
    while i < len(data):
        b = data[i]
        if 9 <= b < 128:
            out.append(b); i += 1; continue
        # Emit a literal run of up to 8 bytes for anything outside the direct range.
        j = i
        run = bytearray()
        while j < len(data) and len(run) < 8 and not (9 <= data[j] < 128):
            run.append(data[j]); j += 1
        if not run:
            out.append(b); i += 1; continue
        out.append(len(run)); out.extend(run); i = j
    return bytes(out)

def make_record0(text_length, text_records, first_resource, last_record, title, author, cover_offset):
    header_len = 0xE8
    rec0 = bytearray(16 + header_len)
    # PalmDOC header
    rec0[0:2] = be16(2)             # PalmDOC compression
    rec0[4:8] = be32(text_length)
    rec0[8:10] = be16(text_records)
    rec0[10:12] = be16(4096)
    rec0[12:14] = be16(0)           # no encryption
    # MOBI header
    rec0[16:20] = b'MOBI'
    rec0[20:24] = be32(header_len)
    rec0[24:28] = be32(2)           # Mobipocket book
    rec0[28:32] = be32(65001)       # UTF-8
    rec0[32:36] = be32(0x12345678)
    rec0[36:40] = be32(6)           # MOBI 6
    rec0[80:84] = be32(first_resource)
    rec0[108:112] = be32(first_resource)
    rec0[112:116] = be32(0xFFFFFFFF)
    rec0[116:120] = be32(0)
    rec0[128:132] = be32(0x40)      # EXTH present
    rec0[192:194] = be16(1)
    rec0[194:196] = be16(last_record)
    rec0[240:242] = be16(0)         # no trailing data
    rec0[244:248] = be32(0xFFFFFFFF)  # no NCX
    exth = bytearray(b'EXTH' + be32(0) + be32(3))
    def exth_rec(t, payload):
        return be32(t) + be32(8 + len(payload)) + payload
    exth += exth_rec(100, author.encode('utf-8'))
    exth += exth_rec(201, be32(cover_offset))
    exth += exth_rec(524, b'zh')
    exth[4:8] = be32(len(exth))
    title_bytes = title.encode('utf-8')
    title_off = 16 + header_len + len(exth)
    rec0[84:88] = be32(title_off)
    rec0[88:92] = be32(len(title_bytes))
    rec0 += exth + title_bytes
    # two NUL bytes and pad to 4
    rec0 += b'\x00\x00'
    while len(rec0) % 4: rec0 += b'\x00'
    return bytes(rec0)

def build(path):
    html = (b'<html><head><title>Test Book</title></head><body>'
            b'<h1>Chapter One</h1><p>Hello &amp; world.</p>'
            b'<mbp:pagebreak/>'
            b'<h1>Chapter Two</h1><p>Second chapter with an image.</p>'
            b'<img recindex="00001"/></body></html>')
    text_records = []
    for i in range(0, len(html), 4096):
        text_records.append(palmdoc_compress(html[i:i+4096]))
    png = bytes.fromhex(
        '89504e470d0a1a0a0000000d494844520000000100000001080600000'
        '01f15c4890000000d49444154789c6360000000020001e221bc330000000049454e44ae426082'
    )
    first_resource = 1 + len(text_records)
    last_record = first_resource
    rec0 = make_record0(len(html), len(text_records), first_resource, last_record, 'Test Book', 'Tester', 0)
    records = [rec0] + text_records + [png]
    num = len(records)
    table_start = 78
    data_start = table_start + num * 8 + 2
    offsets = []
    off = data_start
    for r in records:
        offsets.append(off)
        off += len(r)
    header = bytearray(78)
    name = b'Test Book'.ljust(31, b'\x00') + b'\x00'
    header[0:32] = name
    header[60:64] = b'BOOK'
    header[64:68] = b'MOBI'
    header[68:72] = be32(1)
    header[72:76] = be32(0)
    header[76:78] = be16(num)
    out = bytearray(header)
    for i, r in enumerate(records):
        out += be32(offsets[i]) + bytes([0]) + be32(0)[1:]
    out += b'\x00\x00'
    for r in records:
        out += r
    assert len(out) == data_start + sum(len(r) for r in records)
    open(path, 'wb').write(out)
    print('wrote', path, len(out), 'bytes; text', len(html), 'text_records', len(text_records))

if __name__ == '__main__':
    build(sys.argv[1] if len(sys.argv) > 1 else 'test.mobi')