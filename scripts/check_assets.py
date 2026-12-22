#!/usr/bin/env python3
"""Static checks for the embedded web assets.

The script validates the HTML structure, the identifiers used by the
JavaScript, the in-page anchors and the CSS syntax without launching a
browser. It is meant to run in CI or before flashing the firmware.

Usage:
    python3 scripts/check_assets.py
"""

from __future__ import annotations

import json
import re
import sys
from html.parser import HTMLParser
from pathlib import Path

PROJECT_DIR = Path(__file__).resolve().parent.parent
ASSETS_DIR = PROJECT_DIR / "src" / "assets"
INDEX_HTML = ASSETS_DIR / "index.html"
APP_JS = ASSETS_DIR / "js" / "app.js"
APP_CSS = ASSETS_DIR / "css" / "app.css"

VOID_ELEMENTS = {
    "area", "base", "br", "col", "embed", "hr", "img", "input",
    "link", "meta", "param", "source", "track", "wbr",
}


class AssetParser(HTMLParser):
    """Collects the identifiers, anchors and references of the document."""

    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.ids: list[str] = []
        self.duplicated_ids: list[str] = []
        self.hrefs: list[str] = []
        self.aria_controls: list[str] = []
        self.labels: list[str] = []
        self.stack: list[str] = []
        self.unclosed: list[str] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        attributes = {key: (value or "") for key, value in attrs}
        element_id = attributes.get("id")
        if element_id:
            if element_id in self.ids:
                self.duplicated_ids.append(element_id)
            self.ids.append(element_id)

        href = attributes.get("href")
        if href and href.startswith("#") and len(href) > 1:
            self.hrefs.append(href[1:])

        aria_controls = attributes.get("aria-controls")
        if aria_controls:
            self.aria_controls.extend(aria_controls.split())

        label_for = attributes.get("for")
        if label_for:
            self.labels.append(label_for)

        if tag not in VOID_ELEMENTS:
            self.stack.append(tag)

    def handle_endtag(self, tag: str) -> None:
        if tag in VOID_ELEMENTS:
            return
        if not self.stack:
            self.unclosed.append(f"</{tag}> without an opening tag")
            return
        if self.stack[-1] == tag:
            self.stack.pop()
            return
        if tag in self.stack:
            while self.stack and self.stack[-1] != tag:
                self.unclosed.append(f"<{self.stack.pop()}> was not closed")
            if self.stack:
                self.stack.pop()
            return
        self.unclosed.append(f"</{tag}> without a matching opening tag")


def collect_css_classes(css: str) -> set[str]:
    return set(re.findall(r"\.([A-Za-z_][\w-]*)", css))


def check_css(css: str) -> list[str]:
    errors: list[str] = []
    stripped = re.sub(r"/\*.*?\*/", "", css, flags=re.DOTALL)
    if stripped.count("{") != stripped.count("}"):
        errors.append("the CSS braces are not balanced")
    if stripped.count("(") != stripped.count(")"):
        errors.append("the CSS parentheses are not balanced")
    for match in re.finditer(r"([^{}]+)\{", stripped):
        selector = match.group(1).strip()
        if not selector or selector.startswith("@"):
            continue
        for part in selector.split(","):
            cleaned = re.sub(r"::?[A-Za-z-]+(\([^)]*\))?", "", part).strip()
            cleaned = re.sub(r"\[[^\]]*\]", "", cleaned).strip()
            if not cleaned:
                continue
            if not re.fullmatch(r"[A-Za-z0-9_#.\-\s>*+~,:]+", cleaned):
                errors.append(f"unexpected selector: {part.strip()}")
    return errors


def main() -> int:
    problems: list[str] = []

    html = INDEX_HTML.read_text(encoding="utf-8")
    javascript = APP_JS.read_text(encoding="utf-8")
    css = APP_CSS.read_text(encoding="utf-8")

    parser = AssetParser()
    parser.feed(html)
    parser.close()

    known_ids = set(parser.ids)

    for duplicate in parser.duplicated_ids:
        problems.append(f"duplicate id: {duplicate}")
    for issue in parser.unclosed:
        problems.append(f"malformed HTML: {issue}")
    if parser.stack:
        problems.append(f"unclosed tags: {', '.join(parser.stack)}")

    for target in parser.hrefs + parser.aria_controls + parser.labels:
        if target not in known_ids:
            problems.append(f"reference to a missing id: #{target}")

    queried = set(re.findall(r"""querySelector\(\s*["']#([A-Za-z0-9_-]+)["']""", javascript))
    for element_id in sorted(queried):
        if element_id not in known_ids:
            problems.append(f"the script queries a missing id: #{element_id}")

    css_classes = collect_css_classes(css)
    for class_name in sorted(set(re.findall(r"""className\s*=\s*["']([A-Za-z0-9_-]+)["']""", javascript))):
        if class_name not in css_classes:
            problems.append(f"the script uses a class without CSS rules: .{class_name}")

    problems.extend(check_css(css))

    if problems:
        print("Asset check failed:")
        for problem in problems:
            print(f"  - {problem}")
        return 1

    print(
        "Asset check passed: "
        f"{len(parser.ids)} ids, "
        f"{len(queried)} script references, "
        f"{len(css_classes)} CSS classes."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
