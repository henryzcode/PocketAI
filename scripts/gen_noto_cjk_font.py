#!/usr/bin/env python3
"""Generate packed 4-bit (16-level) FreeType anti-aliased Noto Sans CJK SC Medium
binary font (`assets/noto_cjk_17_aa4.bin`) for ESP32-S3 XIP Flash rendering.

Format (little-endian):
  Header (16 bytes):
    uint32 magic       = 0x34464E50 ("PNF4")
    uint16 glyphCount  = number of glyphs sorted ascending by `cp`
    uint8  lineHeight  = nominal line height (px)
    uint8  spaceAdv    = advance width of ASCII space (px)
    uint8  reserved[8] = 0
  GlyphTable (glyphCount * 12 bytes, sorted by `cp`):
    uint32 offset      = byte offset from start of bitmapData
    uint16 cp          = Unicode BMP codepoint
    uint8  w           = tight bitmap width
    uint8  h           = tight bitmap height
    int8   xOff        = draw X offset relative to penX
    int8   yOff        = draw Y offset relative to line top
    uint8  adv         = horizontal advance (px)
    uint8  pad         = 0
  BitmapData:
    Packed 4-bit grayscale alpha (2 px/byte: high nibble = even col, low nibble = odd col),
    stride = (w + 1) // 2 bytes per row.
"""

import struct
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT_BIN = ROOT / "assets" / "noto_cjk_17_aa4.bin"

CJK_FONT_PATH = "/usr/share/fonts/opentype/noto/NotoSansCJK-Medium.ttc"
CJK_SC_INDEX = 2
FONT_SIZE = 17
Y_BASE = 5  # FreeType top lead offset so CJK cap starts cleanly at yOff ~= 0

TIGHT_PUNCT = set("，。！？、：；")


def collect_codepoints() -> list[int]:
    cps = set(range(0x20, 0x7F))
    # Full GB2312 (symbols 0xA1-0xA9 + all 6,763 Level-1 & Level-2 Simplified Chinese Hanzi 0xB0-0xF7)
    for lead in range(0xA1, 0xF8):
        if 0xAA <= lead <= 0xAF:
            continue
        for trail in range(0xA1, 0xFF):
            try:
                ch = bytes([lead, trail]).decode("gb2312")
                if len(ch) == 1 and ord(ch) <= 0xFFFF:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass
    # Common modern colloquial Hanzi & typographic punctuation
    extras = (
        "嗯哦噢哇呀啦吧呢吗嘛哈嘿哟哎唉咦呵嘎嗷哒嘞呗啰唠喵汪囧怼撸尬"
        "霾炫酷萌宅刷帖赞踩顶逛聊嗨啥咋咱甭—…·“”‘’（）【】《》「」『』"
        "～￥℃°±×÷→←↑↓★☆●○◆■"
    )
    for ch in extras:
        if ord(ch) <= 0xFFFF:
            cps.add(ord(ch))
    return sorted(cps)


def pack_4bit(img: Image.Image) -> bytes:
    w, h = img.size
    px = img.load()
    out = bytearray(((w + 1) // 2) * h)
    pos = 0
    for y in range(h):
        for x in range(0, w, 2):
            v0 = (px[x, y] * 15 + 127) // 255
            v1 = ((px[x + 1, y] * 15 + 127) // 255) if (x + 1 < w) else 0
            out[pos] = (v0 << 4) | v1
            pos += 1
    return bytes(out)


def main() -> None:
    font = ImageFont.truetype(CJK_FONT_PATH, FONT_SIZE, index=CJK_SC_INDEX)
    cps = collect_codepoints()

    scratch = Image.new("L", (64, 64), 0)
    draw = ImageDraw.Draw(scratch)

    records = []
    bitmap_chunks = []
    cur_offset = 0

    for cp in cps:
        ch = chr(cp)
        adv = max(1, min(255, int(round(font.getlength(ch)))))
        if cp == 0x20:
            records.append((0, cp, 0, 0, 0, 0, max(4, adv)))
            continue

        draw.rectangle([0, 0, 63, 63], fill=0)
        draw.text((12, 12), ch, font=font, fill=255)
        bb = scratch.getbbox()
        if bb is None:
            continue

        cropped = scratch.crop(bb)
        w, h = cropped.size
        x_off = max(-128, min(127, bb[0] - 12))
        y_off = max(-128, min(127, (bb[1] - 12) - Y_BASE))
        if ch in TIGHT_PUNCT:
            adv = min(adv, max(11, x_off + w + 4))

        packed = pack_4bit(cropped)
        records.append((cur_offset, cp, w, h, x_off, y_off, adv))
        bitmap_chunks.append(packed)
        cur_offset += len(packed)

    OUT_BIN.parent.mkdir(parents=True, exist_ok=True)
    header = struct.pack(
        "<IHBB8s",
        0x34464E50,  # "PNF4"
        len(records),
        20,  # nominal lineHeight
        5,   # spaceAdv
        b"\x00" * 8,
    )
    table = bytearray()
    for off, cp, w, h, x_off, y_off, adv in records:
        table.extend(struct.pack("<IHBBbbBB", off, cp, w, h, x_off, y_off, adv, 0))

    blob = header + bytes(table) + b"".join(bitmap_chunks)
    OUT_BIN.write_bytes(blob)
    print(
        f"Generated {OUT_BIN} ({len(blob) / 1024:.1f} KB total: "
        f"{len(records)} glyphs, table {len(table) / 1024:.1f} KB, bitmaps {cur_offset / 1024:.1f} KB)"
    )


if __name__ == "__main__":
    main()
