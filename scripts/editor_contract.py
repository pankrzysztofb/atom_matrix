#!/usr/bin/env python3
"""Kontrakt edytora i firmware bez Atoma i bez przeglądarki.

Porównuje bitmapy ikon oraz kolory zapisane w web_editor/index.html
z tabelami w src/runtime.cpp. data/index.html ma być tą samą stroną.
"""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
EDITOR = ROOT / "web_editor" / "index.html"
DATA = ROOT / "data" / "index.html"
RUNTIME = ROOT / "src" / "runtime.cpp"

# Podgląd w edytorze i kolor diody. RED i BLUE różnią się świadomie.
EXPECTED_COLORS = {
    "GREEN": ("#00dc28", (0, 220, 40)),
    "RED": ("#ff2a2a", (255, 0, 0)),
    "BLUE": ("#2f6bff", (0, 90, 255)),
    "YELLOW": ("#ffbe00", (255, 190, 0)),
    "PURPLE": ("#aa00ff", (170, 0, 255)),
    "ORANGE": ("#ff5a00", (255, 90, 0)),
    "WHITE": ("#ffffff", (255, 255, 255)),
}

YELLOW = "#ffbe00"
ORANGE = "#ff5a00"


def fail(message):
    print(message, file=sys.stderr)
    sys.exit(1)


def ints(body):
    return [int(part) for part in re.findall(r"-?\d+", body)]


def js_icons(text):
    start = text.find("const ICON_LIST = [")
    end = text.find("];", start)
    if start < 0 or end < 0:
        fail("Nie znaleziono ICON_LIST w edytorze")
    body = text[start:end]
    found = {}
    for match in re.finditer(r"key:\s*'([A-Z0-9_]+)'.*?pixels:\s*\[(.*?)\]", body, re.S):
        cells = []
        for token in match.group(2).split(","):
            token = token.strip().strip("'\"")
            if not token or token.startswith("//"):
                continue
            if token in ("0", "1", "2"):
                cells.append(int(token))
            elif token.lower() == YELLOW:
                cells.append(1)
            elif token.lower() == ORANGE:
                cells.append(2)
            else:
                fail(f"Nieznany piksel ikony {match.group(1)}: {token}")
        if len(cells) != 25:
            fail(f"Ikona {match.group(1)} ma {len(cells)} pikseli, nie 25")
        found[match.group(1)] = cells
    if not found:
        fail("Parser nie wyciągnął żadnej ikony z edytora")
    return found


def cpp_icons(text):
    found = {}
    for name, body in re.findall(r'\{\s*"([A-Z0-9_]+)"\s*,\s*\{([0-9,\s]+)\}\s*\}', text):
        cells = ints(body)
        if len(cells) != 25:
            fail(f"Ikona firmware {name} ma {len(cells)} pikseli, nie 25")
        found[name] = cells
    chicken = re.search(r"CHICKEN_PX\[25\]\s*=\s*\{([0-9,\s]+)\}", text)
    if not chicken:
        fail("Brak CHICKEN_PX w runtime.cpp")
    cells = ints(chicken.group(1))
    if len(cells) != 25:
        fail(f"CHICKEN_PX ma {len(cells)} pikseli, nie 25")
    found["CHICKEN"] = cells
    return found


def cpp_colors(text):
    found = {}
    for name, r, g, b in re.findall(
        r'\{\s*"([A-Z]+)"\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}', text
    ):
        found[name] = (int(r), int(g), int(b))
    return found


def js_colors(text):
    start = text.find("const MATRIX_COLORS = [")
    end = text.find("];", start)
    if start < 0 or end < 0:
        fail("Nie znaleziono MATRIX_COLORS")
    body = text[start:end]
    return {
        name: hx.lower()
        for name, hx in re.findall(r"id:\s*'([A-Z]+)'[^}]*hex:\s*'(#[0-9a-fA-F]+)'", body)
    }


def main():
    editor = EDITOR.read_text(encoding="utf-8")
    data = DATA.read_text(encoding="utf-8")
    runtime = RUNTIME.read_text(encoding="utf-8")
    if editor != data:
        fail("data/index.html różni się od web_editor/index.html")

    icons_js = js_icons(editor)
    icons_cpp = cpp_icons(runtime)
    for name, cells in icons_js.items():
        if name not in icons_cpp:
            fail(f"Edytor ma ikonę {name}, której nie ma we firmware")
        if cells != icons_cpp[name]:
            fail(f"Piksele ikony {name} różnią się między edytorem a firmware")

    colors_js = js_colors(editor)
    colors_cpp = cpp_colors(runtime)
    if set(colors_js) != set(EXPECTED_COLORS) or set(colors_cpp) != set(EXPECTED_COLORS):
        fail(
            "Zestaw kolorów się zmienił.\n"
            f"edytor: {sorted(colors_js)}\n"
            f"firmware: {sorted(colors_cpp)}\n"
            f"oczekiwane: {sorted(EXPECTED_COLORS)}"
        )
    for name, (hex_color, rgb) in EXPECTED_COLORS.items():
        if colors_js[name] != hex_color:
            fail(f"Podgląd {name} to {colors_js[name]}, a kontrakt trzyma {hex_color}")
        if colors_cpp[name] != rgb:
            fail(f"Dioda {name} to {colors_cpp[name]}, a kontrakt trzyma {rgb}")

    for token in ("tilt", "gyro", "tick"):
        if f"type: '{token}'" not in editor:
            fail(f"Edytor nie składa już typu {token}")
        if f'"{token}"' not in runtime:
            fail(f"Firmware nie czyta już typu {token}")

    print(
        f"Kontrakt OK: {len(icons_js)} ikon edytora, "
        f"{len(icons_cpp)} bitmap firmware, {len(EXPECTED_COLORS)} kolorów"
    )


if __name__ == "__main__":
    main()
