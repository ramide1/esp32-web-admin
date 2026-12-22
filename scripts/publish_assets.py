#!/usr/bin/env python3
"""Publica los recursos web del panel en el dispositivo, ya minificados.

Los recursos que se publican en LittleFS tienen prioridad sobre la copia
incrustada en el firmware. Este script minifica el HTML, el CSS y el
JavaScript y los sube con PUT a /api/files/<ruta>, que es la misma API que
usa el modulo Archivos del panel.

El token de administracion se lee del archivo .env (ADMIN_TOKEN). Se puede
indicar con --token, pero no es recomendable: el valor queda en el historial
del shell y en la lista de procesos. El token nunca se muestra por pantalla.

Uso:
    python3 scripts/publish_assets.py [--host 192.168.0.189] [--port 80]
                                       [--token TOKEN] [--dry-run]
"""

from __future__ import annotations

import argparse
import gzip
import sys
import urllib.error
import urllib.request
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
ASSETS_DIR = PROJECT_DIR / "src" / "assets"
DOTENV_PATH = PROJECT_DIR / ".env"

sys.path.insert(0, str(PROJECT_DIR / "scripts"))

from minify_assets import ASSET_FILES, minified_assets  # noqa: E402


def read_dotenv_value(path: Path, key: str) -> str:
    """Lee un valor del archivo .env sin mostrar su contenido."""
    if not path.is_file():
        return ""
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        name, value = line.split("=", 1)
        if name.strip() != key:
            continue
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in {'"', "'"}:
            value = value[1:-1]
        return value
    return ""


def publish_asset(base_url: str, relative: str, body: bytes, token: str) -> int:
    """Sube un recurso al dispositivo y devuelve el tamano publicado."""
    url = f"{base_url}/api/files/{relative}"
    headers = {"Content-Type": "application/octet-stream"}
    if token:
        # Cabecera propia del panel: "Authorization" la reserva el proxy del
        # tunel para su propia autenticacion basica.
        headers["X-Admin-Token"] = token

    request = urllib.request.Request(url, data=body, method="PUT", headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            status = response.status
            response.read()
    except urllib.error.HTTPError as error:
        detail = error.read().decode("utf-8", errors="replace")[:200]
        raise SystemExit(f"Error al publicar {relative}: HTTP {error.code} {detail}") from error
    except urllib.error.URLError as error:
        raise SystemExit(f"Error al publicar {relative}: {error.reason}") from error

    if status not in (200, 201):
        raise SystemExit(f"Error al publicar {relative}: HTTP {status}")
    return len(body)


def main() -> int:
    parser = argparse.ArgumentParser(description="Publica los recursos web minificados en el ESP32")
    parser.add_argument("--host", default="192.168.0.189", help="Direccion IP del dispositivo")
    parser.add_argument("--port", type=int, default=80, help="Puerto HTTP del dispositivo")
    parser.add_argument(
        "--token",
        default="",
        help=(
            "Token de administracion (por defecto, .env). No es recomendable: "
            "queda en el historial del shell y en la lista de procesos"
        ),
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Muestra el tamano de los recursos sin publicarlos",
    )
    arguments = parser.parse_args()

    token = arguments.token or read_dotenv_value(DOTENV_PATH, "ADMIN_TOKEN")
    base_url = f"http://{arguments.host}:{arguments.port}"

    assets = minified_assets(ASSETS_DIR)
    total = 0
    compressed_total = 0
    for relative in ASSET_FILES:
        content = assets[relative]
        body = content.encode("utf-8")
        original = (ASSETS_DIR / relative).stat().st_size
        size = len(body)
        total += size
        saved = 100.0 - (size * 100.0 / original) if original else 0.0
        # Copia comprimida: el servidor la sirve cuando el navegador admite
        # gzip. Por el tunel SSH el texto viaja a pocos KB/s, asi que la
        # diferencia entre 193 KB y 50 KB decide si el panel llega a cargar.
        compressed = gzip.compress(body, mtime=0)
        compressed_total += len(compressed)
        if arguments.dry_run:
            print(f"{relative}: {original} B -> {size} B ({saved:.1f} % menos), "
                  f"gzip {len(compressed)} B")
            continue
        published = publish_asset(base_url, relative, body, token)
        publish_asset(base_url, relative + ".gz", compressed, token)
        print(f"{relative}: {published} B publicados ({saved:.1f} % menos), "
              f"gzip {len(compressed)} B")

    if not arguments.dry_run:
        print(f"Total publicado: {total} B (+ {compressed_total} B comprimidos) en {base_url}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
