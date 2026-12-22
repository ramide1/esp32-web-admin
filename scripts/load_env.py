"""PlatformIO pre-build script for loading the project's .env file.

The script never prints configuration values. It generates a private C++ header
inside PlatformIO's build directory so secrets are not added to the source tree
or exposed as compiler command-line macros.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

Import("env")  # noqa: F821 - provided by SCons/PlatformIO


PROJECT_DIR = Path(env.subst("$PROJECT_DIR"))  # noqa: F821
BUILD_DIR = Path(env.subst("$BUILD_DIR"))  # noqa: F821
DOTENV_PATH = PROJECT_DIR / ".env"
GENERATED_DIR = BUILD_DIR / "generated"
GENERATED_HEADER = GENERATED_DIR / "app_config_generated.h"
EMBEDDED_ASSETS_HEADER = GENERATED_DIR / "embedded_assets.h"
ASSET_SOURCES = {
    "index_html": PROJECT_DIR / "src" / "assets" / "index.html",
    "app_css": PROJECT_DIR / "src" / "assets" / "css" / "app.css",
    "app_js": PROJECT_DIR / "src" / "assets" / "js" / "app.js",
    "sweetalert2_js": PROJECT_DIR / "src" / "assets" / "js" / "sweetalert2.all.min.js",
}

# El minificador es opcional: si no esta disponible se incrusta el recurso
# tal cual, sin dejar el build sin recursos.
sys.path.insert(0, str(PROJECT_DIR / "scripts"))
try:
    import minify_assets  # noqa: E402
except ImportError:  # pragma: no cover - solo ocurre sin el modulo
    minify_assets = None


DEFAULTS = {
    "WIFI_SSID": "",
    "WIFI_PASSWORD": "",
    "HTTP_PORT": "80",
    "MAX_UPLOAD_BYTES": "524288",
    "ADMIN_TOKEN": "",
    "SITE_NAME": "ESP32 Console",
    "BLUETOOTH_ENABLED": "false",
    "BLUETOOTH_DEVICE_NAME": "ESP32 Admin",
    "PINGGY_ENABLED": "false",
    "PINGGY_HOST": "free.pinggy.io",
    "PINGGY_PORT": "443",
    "PINGGY_SSH_USER": "http",
    "PINGGY_SSH_PASSWORD": "",
    "PINGGY_BASIC_USER": "",
    "PINGGY_BASIC_PASSWORD": "",
    "PINGGY_HOST_KEY_FINGERPRINT": "",
    "QUICKJS_ENABLED": "false",
}

MAX_WIFI_SSID_BYTES = 32
MAX_WIFI_PASSWORD_BYTES = 64
MAX_SITE_NAME_BYTES = 48
MAX_BLUETOOTH_DEVICE_NAME_BYTES = 29


def parse_dotenv(path: Path) -> dict[str, str]:
    """Parse the small, conventional KEY=VALUE subset used by this project."""
    values: dict[str, str] = {}
    if not path.is_file():
        return values

    for line_number, raw_line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("export "):
            line = line[7:].lstrip()
        if "=" not in line:
            raise ValueError(f"Invalid .env entry on line {line_number}: expected KEY=VALUE")

        key, value = line.split("=", 1)
        key = key.strip()
        value = value.strip()
        if not key:
            raise ValueError(f"Invalid .env entry on line {line_number}: empty key")
        if len(value) >= 2 and value[0] == value[-1] and value[0] in {'"', "'"}:
            value = value[1:-1]
        values[key] = value

    return values


def parse_integer(values: dict[str, str], key: str, minimum: int, maximum: int) -> int:
    raw_value = values[key]
    try:
        parsed = int(raw_value, 10)
    except ValueError as exc:
        raise ValueError(f"{key} must be an integer") from exc
    if parsed < minimum or parsed > maximum:
        raise ValueError(f"{key} must be between {minimum} and {maximum}")
    return parsed


def parse_boolean(values: dict[str, str], key: str) -> bool:
    value = values[key].strip().lower()
    if value in {"1", "true", "yes", "on"}:
        return True
    if value in {"0", "false", "no", "off", ""}:
        return False
    raise ValueError(f"{key} must be true or false")


def validate_single_line(value: str, key: str, maximum: int) -> None:
    if len(value.encode("utf-8")) > maximum:
        raise ValueError(f"{key} may not exceed {maximum} UTF-8 bytes")
    if any(ord(character) < 0x20 or ord(character) == 0x7F for character in value):
        raise ValueError(f"{key} may not contain control characters")


def utf8_byte_length(value: str, key: str) -> int:
    try:
        return len(value.encode("utf-8"))
    except UnicodeEncodeError as exc:
        raise ValueError(f"{key} must contain valid UTF-8 text") from exc


def cpp_escape(value: str) -> str:
    """Escape a UTF-8 string as a valid C++ string literal."""
    escaped: list[str] = []
    for byte in value.encode("utf-8"):
        character = chr(byte)
        if character == "\\":
            escaped.append("\\\\")
        elif character == '"':
            escaped.append('\\"')
        elif character == "\n":
            escaped.append("\\n")
        elif character == "\r":
            escaped.append("\\r")
        elif character == "\t":
            escaped.append("\\t")
        elif 0x20 <= byte <= 0x7E:
            escaped.append(character)
        else:
            escaped.append(f"\\{byte:03o}")
    return "".join(escaped)


def load_configuration() -> dict[str, str]:
    file_values = parse_dotenv(DOTENV_PATH)

    unknown_keys = sorted(set(file_values) - set(DEFAULTS))
    if unknown_keys:
        print(f"PlatformIO: ignoring unknown .env keys: {', '.join(unknown_keys)}")

    values = {
        key: os.environ.get(key, file_values.get(key, default))
        for key, default in DEFAULTS.items()
    }

    wifi_ssid_bytes = utf8_byte_length(values["WIFI_SSID"], "WIFI_SSID")
    if wifi_ssid_bytes > MAX_WIFI_SSID_BYTES:
        raise ValueError(f"WIFI_SSID may not exceed {MAX_WIFI_SSID_BYTES} bytes")

    wifi_password_bytes = utf8_byte_length(values["WIFI_PASSWORD"], "WIFI_PASSWORD")
    if wifi_password_bytes > MAX_WIFI_PASSWORD_BYTES:
        raise ValueError(f"WIFI_PASSWORD may not exceed {MAX_WIFI_PASSWORD_BYTES} bytes")

    values["HTTP_PORT"] = str(parse_integer(values, "HTTP_PORT", 1, 65535))
    values["MAX_UPLOAD_BYTES"] = str(
        parse_integer(values, "MAX_UPLOAD_BYTES", 1, 2 * 1024 * 1024)
    )

    if len(values["ADMIN_TOKEN"]) > 128:
        raise ValueError("ADMIN_TOKEN may not exceed 128 characters")

    # Bluetooth Low Energy: el nombre se anuncia en la publicidad BLE, asi que
    # tiene que caber en el campo de nombre completo (29 bytes con el prefijo
    # de tipo que anade la pila).
    bluetooth_enabled = parse_boolean(values, "BLUETOOTH_ENABLED")
    values["BLUETOOTH_ENABLED"] = "true" if bluetooth_enabled else "false"
    bluetooth_name = " ".join(values["BLUETOOTH_DEVICE_NAME"].split())
    if not bluetooth_name:
        raise ValueError("BLUETOOTH_DEVICE_NAME must not be empty")
    if utf8_byte_length(bluetooth_name, "BLUETOOTH_DEVICE_NAME") > MAX_BLUETOOTH_DEVICE_NAME_BYTES:
        raise ValueError(
            f"BLUETOOTH_DEVICE_NAME may not exceed {MAX_BLUETOOTH_DEVICE_NAME_BYTES} bytes"
        )
    validate_single_line(bluetooth_name, "BLUETOOTH_DEVICE_NAME", MAX_BLUETOOTH_DEVICE_NAME_BYTES)
    values["BLUETOOTH_DEVICE_NAME"] = bluetooth_name

    tunnel_enabled = parse_boolean(values, "PINGGY_ENABLED")
    values["PINGGY_ENABLED"] = "true" if tunnel_enabled else "false"
    values["PINGGY_PORT"] = str(parse_integer(values, "PINGGY_PORT", 1, 65535))
    validate_single_line(values["PINGGY_HOST"], "PINGGY_HOST", 253)
    validate_single_line(values["PINGGY_SSH_USER"], "PINGGY_SSH_USER", 64)
    validate_single_line(values["PINGGY_SSH_PASSWORD"], "PINGGY_SSH_PASSWORD", 128)
    validate_single_line(values["PINGGY_BASIC_USER"], "PINGGY_BASIC_USER", 64)
    validate_single_line(values["PINGGY_BASIC_PASSWORD"], "PINGGY_BASIC_PASSWORD", 128)

    if not values["PINGGY_HOST"] or any(
        not (character.isascii() and (character.isalnum() or character in ".-"))
        for character in values["PINGGY_HOST"]
    ):
        raise ValueError("PINGGY_HOST must be a DNS hostname")
    if not values["PINGGY_SSH_USER"] or ":" in values["PINGGY_SSH_USER"]:
        raise ValueError("PINGGY_SSH_USER must be non-empty and may not contain ':'")

    fingerprint = values["PINGGY_HOST_KEY_FINGERPRINT"]
    if fingerprint and (
        not fingerprint.startswith("SHA256:")
        or len(fingerprint) != 50
        or any(character not in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
               for character in fingerprint[7:])
    ):
        raise ValueError("PINGGY_HOST_KEY_FINGERPRINT must be an OpenSSH SHA256 fingerprint")

    for key in ("PINGGY_BASIC_USER", "PINGGY_BASIC_PASSWORD"):
        if ":" in values[key]:
            raise ValueError(f"{key} may not contain ':'")

    if tunnel_enabled:
        if not values["ADMIN_TOKEN"]:
            # El token del panel es opcional: si esta vacio, la unica proteccion
            # de la URL publica es la autenticacion basica del tunel. Se avisa
            # en voz alta en cada build.
            print(
                "PlatformIO: WARNING: the tunnel is published without an administration "
                "token; only the tunnel's HTTP basic authentication protects it."
            )
        if not values["PINGGY_BASIC_USER"] or not values["PINGGY_BASIC_PASSWORD"]:
            raise ValueError("PINGGY_ENABLED requires PINGGY_BASIC_USER and PINGGY_BASIC_PASSWORD")
        if not fingerprint:
            raise ValueError("PINGGY_ENABLED requires PINGGY_HOST_KEY_FINGERPRINT")

    # Runtime de scripts (QuickJS): necesita unos 150 KB de heap libre para
    # crear el contexto, asi que solo se activa en placas con RAM de sobra.
    quickjs_enabled = parse_boolean(values, "QUICKJS_ENABLED")
    values["QUICKJS_ENABLED"] = "true" if quickjs_enabled else "false"

    # Nombre del panel: se muestra en el titulo, en la marca y en la terminal.
    site_name = " ".join(values["SITE_NAME"].split())
    if not site_name:
        site_name = DEFAULTS["SITE_NAME"]
    if utf8_byte_length(site_name, "SITE_NAME") > MAX_SITE_NAME_BYTES:
        raise ValueError(f"SITE_NAME may not exceed {MAX_SITE_NAME_BYTES} bytes")
    for character in site_name:
        if ord(character) < 0x20:
            raise ValueError("SITE_NAME may not contain control characters")
    values["SITE_NAME"] = site_name

    return values


def cpp_raw_string(value: str) -> str:
    """Render text as a C++ raw string literal with a collision-free delimiter."""
    for suffix in ("", "1", "2", "3", "4", "5", "6", "7", "8", "9"):
        delimiter = f"ESPADMIN{suffix}"
        terminator = f"){delimiter}\""
        if terminator not in value:
            return f'R"{delimiter}({value}){delimiter}"'
    raise ValueError("Unable to create a collision-free C++ raw string delimiter")


def render_embedded_assets() -> str:
    sections = []
    for symbol, path in ASSET_SOURCES.items():
        if not path.is_file():
            raise ValueError(f"Embedded asset is missing: {path.relative_to(PROJECT_DIR)}")
        content = path.read_text(encoding="utf-8")
        if minify_assets is not None:
            # Los recursos se incrustan minificados: la flash del ESP32 es
            # escasa y el panel no cambia al minificar.
            content = minify_assets.minify_text(path)
        sections.append(
            f"inline constexpr char {symbol}[] = {cpp_raw_string(content)};\n"
            f"inline constexpr std::size_t {symbol}_size = sizeof({symbol}) - 1;"
        )

    return """// Generated by scripts/load_env.py. Do not edit or commit this file.
#pragma once

#include <cstddef>

namespace esp_admin::assets {

""" + "\n\n".join(sections) + """

}  // namespace esp_admin::assets
"""


def render_header(values: dict[str, str]) -> str:
    return f"""// Generated by scripts/load_env.py. Do not edit or commit this file.
#pragma once

#include <cstdint>

// Bluetooth Low Energy: 1 si el firmware incluye el servicio BLE. Es una
// macro (y no una constante) para poder eliminar el servicio del binario.
#define BLUETOOTH_ENABLED {1 if values['BLUETOOTH_ENABLED'] == 'true' else 0}
#define QUICKJS_ENABLED {1 if values['QUICKJS_ENABLED'] == 'true' else 0}

namespace esp_admin::config {{

inline constexpr char wifi_ssid[] = "{cpp_escape(values['WIFI_SSID'])}";
inline constexpr char wifi_password[] = "{cpp_escape(values['WIFI_PASSWORD'])}";
inline constexpr char admin_token[] = "{cpp_escape(values['ADMIN_TOKEN'])}";
inline constexpr char site_name[] = "{cpp_escape(values['SITE_NAME'])}";
inline constexpr bool bluetooth_enabled = {values['BLUETOOTH_ENABLED']};
inline constexpr char bluetooth_device_name[] = "{cpp_escape(values['BLUETOOTH_DEVICE_NAME'])}";
inline constexpr bool pinggy_enabled = {values['PINGGY_ENABLED']};
inline constexpr bool quickjs_enabled = {values['QUICKJS_ENABLED']};
inline constexpr char pinggy_host[] = "{cpp_escape(values['PINGGY_HOST'])}";
inline constexpr char pinggy_ssh_user[] = "{cpp_escape(values['PINGGY_SSH_USER'])}";
inline constexpr char pinggy_ssh_password[] = "{cpp_escape(values['PINGGY_SSH_PASSWORD'])}";
inline constexpr char pinggy_basic_user[] = "{cpp_escape(values['PINGGY_BASIC_USER'])}";
inline constexpr char pinggy_basic_password[] = "{cpp_escape(values['PINGGY_BASIC_PASSWORD'])}";
inline constexpr char pinggy_host_key_fingerprint[] = "{cpp_escape(values['PINGGY_HOST_KEY_FINGERPRINT'])}";
inline constexpr std::uint16_t http_port = {values['HTTP_PORT']};
inline constexpr std::uint16_t pinggy_port = {values['PINGGY_PORT']};
inline constexpr std::uint32_t max_upload_bytes = {values['MAX_UPLOAD_BYTES']};

}}  // namespace esp_admin::config
"""


def main() -> None:
    try:
        values = load_configuration()
    except ValueError as exc:
        raise SystemExit(f"PlatformIO configuration error: {exc}") from exc

    GENERATED_DIR.mkdir(parents=True, exist_ok=True)
    content = render_header(values)
    if not GENERATED_HEADER.is_file() or GENERATED_HEADER.read_text(encoding="utf-8") != content:
        GENERATED_HEADER.write_text(content, encoding="utf-8")

    try:
        assets_content = render_embedded_assets()
    except ValueError as exc:
        raise SystemExit(f"PlatformIO asset error: {exc}") from exc
    if (
        not EMBEDDED_ASSETS_HEADER.is_file()
        or EMBEDDED_ASSETS_HEADER.read_text(encoding="utf-8") != assets_content
    ):
        EMBEDDED_ASSETS_HEADER.write_text(assets_content, encoding="utf-8")

    source = ".env" if DOTENV_PATH.is_file() else "defaults (no .env file)"
    print(f"PlatformIO: loaded ESP32 configuration from {source}")


main()
