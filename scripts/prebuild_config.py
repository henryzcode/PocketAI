"""PlatformIO pre-build script: embeds settings.json and parses .env into generated headers."""

import json
import os

Import("env")

PROJECT_DIR = env.subst("$PROJECT_DIR")
INCLUDE_DIR = os.path.join(PROJECT_DIR, "include")


def write_if_changed(path: str, content: str) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.isfile(path):
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == content:
                return
    with open(path, "w", encoding="utf-8") as f:
        f.write(content)


def c_escape(val: str) -> str:
    return (
        val.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\r", "")
        .replace("\n", "\\n")
    )


def generate_embedded_settings() -> None:
    settings_path = os.path.join(PROJECT_DIR, "settings.json")
    if not os.path.isfile(settings_path):
        raise FileNotFoundError(f"Missing required settings.json at {settings_path}")

    with open(settings_path, "r", encoding="utf-8") as f:
        raw_text = f.read()

    # Validate JSON at compile time so typos fail fast
    parsed = json.loads(raw_text)
    minified = json.dumps(parsed, ensure_ascii=False, separators=(",", ":"))
    raw_bytes = minified.encode("utf-8") + b"\x00"

    hex_lines = []
    for i in range(0, len(raw_bytes), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in raw_bytes[i : i + 16])
        hex_lines.append(f"    {chunk},")

    header = (
        "// Auto-generated from settings.json by scripts/prebuild_config.py\n"
        "#pragma once\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n\n"
        "static const uint8_t kEmbeddedSettingsJsonBytes[] = {\n"
        + "\n".join(hex_lines)
        + "\n};\n"
        "static const char *const kEmbeddedSettingsJson = "
        "reinterpret_cast<const char *>(kEmbeddedSettingsJsonBytes);\n"
    )
    write_if_changed(os.path.join(INCLUDE_DIR, "embedded_settings.h"), header)


def parse_dotenv(path: str) -> dict:
    values = {}
    if not os.path.isfile(path):
        return values
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("#") or "=" not in s:
                continue
            key, val = s.split("=", 1)
            key = key.strip()
            val = val.strip()
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
                val = val[1:-1]
            values[key] = val
    return values


def generate_secrets_header() -> None:
    env_path = os.path.join(PROJECT_DIR, ".env")
    kv = parse_dotenv(env_path)

    keys = [
        ("SECRET_WIFI_SSID", "WIFI_SSID", ""),
        ("SECRET_WIFI_PASSWORD", "WIFI_PASSWORD", ""),
        ("SECRET_STT_API_URL", "STT_API_URL", "https://api.siliconflow.cn/v1/audio/transcriptions"),
        ("SECRET_STT_API_KEY", "STT_API_KEY", ""),
        ("SECRET_STT_MODEL", "STT_MODEL", "FunAudioLLM/SenseVoiceSmall"),
        ("SECRET_LOCAL_STT_API_URL", "LOCAL_STT_API_URL", ""),
        ("SECRET_LOCAL_STT_API_KEY", "LOCAL_STT_API_KEY", ""),
        ("SECRET_LOCAL_STT_MODEL", "LOCAL_STT_MODEL", "whisper-1"),
        ("SECRET_LLM_API_URL", "LLM_API_URL", "https://api.deepseek.com/v1/chat/completions"),
        ("SECRET_LLM_API_KEY", "LLM_API_KEY", ""),
        ("SECRET_LLM_MODEL", "LLM_MODEL", "deepseek-chat"),
        ("SECRET_TTS_API_URL", "TTS_API_URL", ""),
        ("SECRET_TTS_API_KEY", "TTS_API_KEY", ""),
        ("SECRET_TTS_MODEL", "TTS_MODEL", ""),
        ("SECRET_TTS_VOICE", "TTS_VOICE", ""),
        # Volcengine (火山引擎: 火山方舟 LLM + 豆包语音 STT / TTS)
        ("SECRET_VOLC_LLM_API_URL", "VOLC_LLM_API_URL", "https://ark.cn-beijing.volces.com/api/v3/chat/completions"),
        ("SECRET_VOLC_LLM_API_KEY", "VOLC_LLM_API_KEY", ""),
        ("SECRET_VOLC_LLM_MODEL", "VOLC_LLM_MODEL", ""),
        ("SECRET_VOLC_APP_ID", "VOLC_APP_ID", ""),
        ("SECRET_VOLC_ACCESS_TOKEN", "VOLC_ACCESS_TOKEN", ""),
        ("SECRET_VOLC_STT_API_URL", "VOLC_STT_API_URL", "https://openspeech.bytedance.com/api/v3/auc/bigmodel/recognize/flash"),
        ("SECRET_VOLC_STT_APP_ID", "VOLC_STT_APP_ID", ""),
        ("SECRET_VOLC_STT_ACCESS_TOKEN", "VOLC_STT_ACCESS_TOKEN", ""),
        ("SECRET_VOLC_STT_RESOURCE_ID", "VOLC_STT_RESOURCE_ID", "volc.bigasr.auc_turbo"),
        ("SECRET_VOLC_TTS_API_URL", "VOLC_TTS_API_URL", "https://openspeech.bytedance.com/api/v3/tts/unidirectional"),
        ("SECRET_VOLC_TTS_APP_ID", "VOLC_TTS_APP_ID", ""),
        ("SECRET_VOLC_TTS_ACCESS_TOKEN", "VOLC_TTS_ACCESS_TOKEN", ""),
        ("SECRET_VOLC_TTS_RESOURCE_ID", "VOLC_TTS_RESOURCE_ID", "seed-tts-2.0"),
        ("SECRET_VOLC_TTS_CLUSTER", "VOLC_TTS_CLUSTER", "volcano_tts"),
        ("SECRET_VOLC_TTS_VOICE", "VOLC_TTS_VOICE", "zh_female_vv_uranus_bigtts"),
        # Android Wireless ADB (adb tcpip 5555)
        ("SECRET_ANDROID_ADB_HOST", "ANDROID_ADB_HOST", ""),
        ("SECRET_ANDROID_ADB_PORT", "ANDROID_ADB_PORT", ""),
    ]

    lines = [
        "// Auto-generated from .env by scripts/prebuild_config.py (gitignored)",
        "#pragma once",
        "",
    ]
    for macro, env_key, default_val in keys:
        val = kv.get(env_key, default_val)
        lines.append(f'#define {macro} "{c_escape(val)}"')
    lines.append("")

    write_if_changed(os.path.join(INCLUDE_DIR, "secrets_gen.h"), "\n".join(lines))


generate_embedded_settings()
generate_secrets_header()
