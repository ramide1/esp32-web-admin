#!/usr/bin/env python3
"""Minifica los recursos web del panel antes de incrustarlos o publicarlos.

El panel se sirve desde LittleFS (y desde una copia incrustada en el
firmware). Minificar los recursos ahorra espacio tanto en la flash como en
la particion de archivos:

  * scripts/load_env.py incrusta en el binario los recursos minificados.
  * scripts/publish_assets.py publica en LittleFS los recursos minificados.

El HTML y el CSS se minifican con este modulo (sin dependencias externas).
El JavaScript se minifica con `bun build --minify` cuando Bun esta
disponible; si no lo esta, el archivo se copia tal cual y se avisa por
pantalla.

Uso:
    python3 scripts/minify_assets.py --out .pio/build/nodemcu-32s/minified
"""

from __future__ import annotations

import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
ASSETS_DIR = PROJECT_DIR / "src" / "assets"

# Recursos que se publican en el dispositivo. El orden no importa.
ASSET_FILES = (
    "index.html",
    "css/app.css",
    "js/app.js",
    "js/sweetalert2.all.min.js",
)


# Elementos en linea: el espacio entre ellos essignificanto.
INLINE_TAGS = {
    "a", "abbr", "b", "bdi", "bdo", "button", "cite", "code", "data", "dfn",
    "em", "i", "img", "input", "kbd", "label", "mark", "output", "q", "s",
    "samp", "select", "small", "span", "strong", "sub", "sup", "time", "u",
    "var", "svg", "g", "path", "circle", "rect", "line", "polyline",
    "polygon", "text", "tspan", "defs", "use",
}

# Elementos cuyo contenido se copia sin tocar.
RAW_TEXT_TAGS = {"script", "style", "pre", "textarea"}

_TAG_NAME_RE = re.compile(r"^</?\s*([A-Za-z][A-Za-z0-9:-]*)")


def _tag_name(token: str) -> str:
    match = _TAG_NAME_RE.match(token)
    return match.group(1).lower() if match else ""


def _find_tag_end(html: str, start: int) -> int:
    """Devuelve el indice justo despues del cierre de la etiqueta."""
    index = start + 1
    length = len(html)
    while index < length:
        character = html[index]
        if character in "\"'":
            quote = character
            index += 1
            while index < length:
                if html[index] == "\\":
                    index += 2
                    continue
                if html[index] == quote:
                    index += 1
                    break
                index += 1
            continue
        if character == ">":
            return index + 1
        index += 1
    return length


def _find_raw_text_end(html: str, start: int, name: str) -> int:
    """Devuelve el indice del cierre del elemento de texto sin formato."""
    closing = f"</{name}"
    lowered = html.lower()
    index = lowered.find(closing, start)
    if index < 0:
        return len(html)
    end = _find_tag_end(html, index)
    return end


def _minify_tag(tag: str) -> str:
    """Reduce los espacios en blanco dentro de una etiqueta."""
    if tag.startswith("<!"):
        return tag

    out: list[str] = []
    index = 0
    length = len(tag)
    while index < length:
        character = tag[index]
        if character in "\"'":
            quote = character
            end = index + 1
            while end < length:
                if tag[end] == "\\":
                    end += 2
                    continue
                if tag[end] == quote:
                    end += 1
                    break
                end += 1
            out.append(tag[index:end])
            index = end
            continue
        if character.isspace():
            end = index
            while end < length and tag[end].isspace():
                end += 1
            # No hace falta un espacio delante del cierre de la etiqueta.
            if end < length and tag[end] == ">":
                index = end
                continue
            if end < length and tag[end] == "/" and end + 1 < length and tag[end + 1] == ">":
                index = end
                continue
            out.append(" ")
            index = end
            continue
        out.append(character)
        index += 1
    return "".join(out)


def minify_html(html: str) -> str:
    """Minifica el HTML del panel conservando el texto y los atributos."""
    tokens: list[tuple[str, str]] = []
    index = 0
    length = len(html)

    while index < length:
        if html.startswith("<!--", index):
            end = html.find("-->", index + 4)
            index = length if end < 0 else end + 3
            continue
        if html[index] == "<":
            end = _find_tag_end(html, index)
            tag = _minify_tag(html[index:end])
            name = _tag_name(tag)
            tokens.append(("tag", tag))
            index = end
            if name in RAW_TEXT_TAGS and not tag.startswith("</") and not tag.endswith("/>"):
                raw_end = _find_raw_text_end(html, index, name)
                tokens.append(("raw", html[index:raw_end]))
                index = raw_end
            continue
        end = html.find("<", index)
        if end < 0:
            end = length
        tokens.append(("text", html[index:end]))
        index = end

    out: list[str] = []
    for position, (kind, value) in enumerate(tokens):
        if kind == "raw":
            out.append(value)
            continue
        if kind == "tag":
            out.append(value)
            continue

        collapsed = re.sub(r"\s+", " ", value)
        if collapsed.strip():
            out.append(collapsed)
            continue

        # Texto formado solo por espacios: se conserva unicamente entre dos
        # elementos en linea, donde el espacio si forma parte del contenido.
        previous_name = ""
        next_name = ""
        for previous_kind, previous_value in reversed(tokens[:position]):
            if previous_kind == "tag":
                previous_name = _tag_name(previous_value)
                break
            if previous_kind == "raw":
                previous_name = ""
                break
        for next_kind, next_value in tokens[position + 1:]:
            if next_kind == "tag":
                next_name = _tag_name(next_value)
                break
            if next_kind == "raw":
                next_name = ""
                break
        if previous_name in INLINE_TAGS and next_name in INLINE_TAGS:
            out.append(" ")

    return "".join(out)


def minify_css(css: str) -> str:
    """Minifica el CSS del panel."""
    out: list[str] = []
    index = 0
    length = len(css)

    while index < length:
        character = css[index]
        if css.startswith("/*", index):
            end = css.find("*/", index + 2)
            index = length if end < 0 else end + 2
            continue
        if character in "\"'":
            quote = character
            end = index + 1
            while end < length:
                if css[end] == "\\":
                    end += 2
                    continue
                if css[end] == quote:
                    end += 1
                    break
                end += 1
            out.append(css[index:end])
            index = end
            continue
        if character.isspace():
            end = index
            while end < length and css[end].isspace():
                end += 1
            out.append(" ")
            index = end
            continue
        out.append(character)
        index += 1

    text = "".join(out)

    # Se eliminan los espacios alrededor de los separadores, siempre fuera de
    # las cadenas, que ya se han copiado literalmente.
    result: list[str] = []
    index = 0
    length = len(text)
    while index < length:
        character = text[index]
        if character in "\"'":
            quote = character
            end = index + 1
            while end < length:
                if text[end] == "\\":
                    end += 2
                    continue
                if text[end] == quote:
                    end += 1
                    break
                end += 1
            result.append(text[index:end])
            index = end
            continue
        if character.isspace():
            end = index
            while end < length and text[end].isspace():
                end += 1
            following = text[end] if end < length else ""
            previous = result[-1][-1] if result and result[-1] else ""
            if following in "{};:,>" and previous not in "{};:,>+~(":
                index = end
                continue
            if previous in "{};:,>+~(" and following not in "":
                index = end
                continue
            result.append(" ")
            index = end
            continue
        if character == ";":
            # El ultimo punto y coma de cada bloque no hace falta.
            end = index + 1
            while end < length and text[end].isspace():
                end += 1
            if end < length and text[end] == "}":
                index = end
                continue
            result.append(";")
            index = end
            continue
        result.append(character)
        index += 1

    return "".join(result).strip()


def _bun_executable() -> str | None:
    return shutil.which("bun")


def minify_js(js: str, source: Path | None = None) -> str:
    """Minifica el JavaScript con Bun. Devuelve el original si no esta disponible."""
    bun = _bun_executable()
    if bun is None:
        print("Minificador: Bun no esta disponible, el JavaScript no se minifica")
        return js

    with tempfile.TemporaryDirectory(prefix="esp32-minify-") as temporary:
        temporary_path = Path(temporary)
        if source is not None:
            entry = temporary_path / source.name
            entry.write_text(js, encoding="utf-8")
        else:
            entry = temporary_path / "app.js"
            entry.write_text(js, encoding="utf-8")
        output = temporary_path / "app.min.js"
        result = subprocess.run(
            [
                bun,
                "build",
                str(entry),
                "--minify",
                "--target",
                "browser",
                "--outfile",
                str(output),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        if result.returncode != 0 or not output.is_file():
            print(f"Minificador: Bun no pudo minificar el JavaScript: {result.stderr.strip()}")
            return js
        return output.read_text(encoding="utf-8")


def minify_json(text: str) -> str:
    """Minifica un JSON quitando los espacios superfluos.

    Los manifiestos de los modulos se incrustan en el firmware: quitarlos
    ahorra un poco de flash. Si el JSON no es valido se devuelve tal cual
    (el firmware lo rechazara con su propio mensaje de error).
    """
    try:
        value = json.loads(text)
    except json.JSONDecodeError:
        return text
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False)


def minify_text(path: Path) -> str:
    """Minifica un recurso web segun su extension."""
    text = path.read_text(encoding="utf-8")
    suffix = path.suffix.lower()
    if suffix in {".html", ".htm"}:
        return minify_html(text)
    if suffix == ".css":
        return minify_css(text)
    if suffix == ".json":
        return minify_json(text)
    if suffix in {".js", ".mjs"}:
        if ".min." in path.name:
            # El archivo ya viene minificado de su distributions.
            return text
        return minify_js(text, path)
    return text


def minified_assets(source_dir: Path | None = None) -> dict[str, str]:
    """Devuelve el contenido minificado de cada recurso del panel."""
    base = source_dir or ASSETS_DIR
    result: dict[str, str] = {}
    for relative in ASSET_FILES:
        path = base / relative
        if not path.is_file():
            raise FileNotFoundError(f"No se encuentra el recurso: {relative}")
        result[relative] = minify_text(path)
    return result


def write_minified_assets(output_dir: Path, source_dir: Path | None = None) -> list[tuple[str, int, int]]:
    """Escribe los recursos minificados y devuelve el tamano de cada uno."""
    base = source_dir or ASSETS_DIR
    written: list[tuple[str, int, int]] = []
    for relative, content in minified_assets(base).items():
        target = output_dir / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content, encoding="utf-8")
        original = (base / relative).stat().st_size
        written.append((relative, original, len(content.encode("utf-8"))))
    return written


def main() -> int:
    import argparse

    parser = argparse.ArgumentParser(description="Minifica los recursos web del panel")
    parser.add_argument(
        "--out",
        type=Path,
        default=PROJECT_DIR / ".pio" / "build" / "minified",
        help="Directorio donde se escriben los recursos minificados",
    )
    parser.add_argument(
        "--source",
        type=Path,
        default=ASSETS_DIR,
        help="Directorio con los recursos originales",
    )
    arguments = parser.parse_args()

    try:
        written = write_minified_assets(arguments.out, arguments.source)
    except FileNotFoundError as error:
        print(f"Error: {error}")
        return 1

    total_original = 0
    total_minified = 0
    for relative, original, minified in written:
        total_original += original
        total_minified += minified
        saved = 100.0 - (minified * 100.0 / original) if original else 0.0
        print(f"{relative}: {original} B -> {minified} B ({saved:.1f} % menos)")
    if total_original:
        saved = 100.0 - (total_minified * 100.0 / total_original)
        print(f"Total: {total_original} B -> {total_minified} B ({saved:.1f} % menos)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
