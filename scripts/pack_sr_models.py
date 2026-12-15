#!/usr/bin/env python3
"""Download official Espressif ESP-SR models and pack them into models/srmodels.bin."""

import argparse
import os
import struct
import sys
import urllib.request

RAW_BASE = "https://raw.githubusercontent.com/espressif/esp-sr/master/model"

WN9_FILES = ["_MODEL_INFO_", "wn9_data", "wn9_index"]
VAD1_FILES = ["_MODEL_INFO_", "vadn1_data", "vadn1_index"]
MN7_FILES = ["_MODEL_INFO_", "mn7_data", "mn7_index", "vocab"]
FST_FILES = ["commands_cn.txt", "commands_en.txt"]


def pack_str(text: str, max_len: int) -> bytes:
    raw = text.encode("utf-8")
    if len(raw) > max_len:
        raise ValueError(f"Name too long ({len(raw)} > {max_len}): {text}")
    return raw + b"\x00" * (max_len - len(raw))


def download_file(url: str, dst: str) -> bytes:
    if os.path.isfile(dst) and os.path.getsize(dst) > 0:
        with open(dst, "rb") as f:
            return f.read()
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tmp = dst + ".part"
    print(f"Downloading {url} ...", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "PocketAI-ModelPacker/1.0"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        total = int(resp.headers.get("Content-Length", "0") or 0)
        buf = bytearray()
        next_report = 256 * 1024
        while True:
            chunk = resp.read(65536)
            if not chunk:
                break
            buf.extend(chunk)
            if total > 512 * 1024 and len(buf) >= next_report:
                print(f"  {len(buf) / 1024:.0f} / {total / 1024:.0f} KB", flush=True)
                next_report += 512 * 1024
    with open(tmp, "wb") as f:
        f.write(buf)
    os.replace(tmp, dst)
    return bytes(buf)


def pack_models(models_map: dict, out_file: str) -> None:
    model_num = len(models_map)
    file_num = sum(len(files) for files in models_map.values())
    header_len = 4 + model_num * (32 + 4) + file_num * (32 + 4 + 4)

    header = bytearray(struct.pack("<I", model_num))
    payload = bytearray()

    for model_name, files in models_map.items():
        header.extend(pack_str(model_name, 32))
        header.extend(struct.pack("<I", len(files)))
        for file_name, data in files.items():
            header.extend(pack_str(file_name, 32))
            header.extend(struct.pack("<I", header_len + len(payload)))
            header.extend(struct.pack("<I", len(data)))
            payload.extend(data)

    assert len(header) == header_len
    total = len(header) + len(payload)
    os.makedirs(os.path.dirname(out_file), exist_ok=True)
    with open(out_file, "wb") as f:
        f.write(header)
        f.write(payload)

    max_part = 0x3E0000
    print(f"Packed {out_file}: {total} bytes ({total / 1024:.1f} KB / {max_part / 1024:.0f} KB limit)")
    if total > max_part:
        raise RuntimeError(f"srmodels.bin ({total} B) exceeds esp_sr_16.csv model partition ({max_part} B)")


def main() -> int:
    parser = argparse.ArgumentParser(description="Fetch & pack ESP-SR WakeNet9 + VadNet1 + MultiNet7 models")
    parser.add_argument(
        "wakenets",
        nargs="*",
        default=["wn9_nihaoxiaozhi", "wn9_hiesp"],
        help="One or two WakeNet9 models (default: wn9_nihaoxiaozhi wn9_hiesp)",
    )
    parser.add_argument("--vad", default="vadnet1_medium", help="VadNet1 model name (or 'none')")
    parser.add_argument("--mn", default="mn7_cn", help="Chinese MultiNet7 model name (or 'none')")
    parser.add_argument("--out", default="models/srmodels.bin", help="Output binary path")
    parser.add_argument("--cache", default="models/cache", help="Local cache directory")
    args = parser.parse_args()

    models_map = {}

    for wn in args.wakenets:
        wn_files = {}
        for fname in WN9_FILES:
            url = f"{RAW_BASE}/wakenet_model/{wn}/{fname}"
            dst = os.path.join(args.cache, wn, fname)
            wn_files[fname] = download_file(url, dst)
        models_map[wn] = wn_files

    if args.vad and args.vad.lower() != "none":
        vad_files = {}
        for fname in VAD1_FILES:
            url = f"{RAW_BASE}/vadnet_model/{args.vad}/{fname}"
            dst = os.path.join(args.cache, args.vad, fname)
            vad_files[fname] = download_file(url, dst)
        models_map[args.vad] = vad_files

    if args.mn and args.mn.lower() != "none":
        mn_files = {}
        for fname in MN7_FILES:
            url = f"{RAW_BASE}/multinet_model/{args.mn}/{fname}"
            dst = os.path.join(args.cache, args.mn, fname)
            mn_files[fname] = download_file(url, dst)
        models_map[args.mn] = mn_files

        # Minimal valid fst files (id,phrase format) avoid 300+ default command parse delays at boot;
        # active wake phrases are registered dynamically via esp_mn_commands_phoneme_add().
        models_map["fst"] = {
            "commands_cn.txt": b"1,xiao zhi xiao zhi\n",
            "commands_en.txt": b"1,hi esp\n",
        }

    pack_models(models_map, args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
