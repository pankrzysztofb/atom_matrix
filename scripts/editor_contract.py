#!/usr/bin/env python3
"""Kontrakt edytora i firmware bez Atoma i bez przeglądarki.

Porównuje bitmapy ikon, kolory, typy węzłów JSON AST oraz składnię JS
zapisane w web_editor/index.html z tabelami i interpreterem w src/runtime.cpp.
Sprawdza też poprawność DEMO_JSON w include/demo_program.h oraz identyczność data/index.html.
"""

from html.parser import HTMLParser
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
EDITOR = ROOT / "web_editor" / "index.html"
DATA = ROOT / "data" / "index.html"
RUNTIME = ROOT / "src" / "runtime.cpp"
DEMO = ROOT / "include" / "demo_program.h"
BLE_PROTO = ROOT / "include" / "ble_protocol.h"
WEB_DIR = ROOT / "web_editor"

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


def check_ast_types(editor, runtime):
    gen_start = editor.find("function valueExpr(block)")
    if gen_start < 0:
        fail("Nie znaleziono function valueExpr(block) w edytorze")
    gen_payload = editor.find("function generateRobotPayload()", gen_start)
    if gen_payload < 0:
        fail("Nie znaleziono function generateRobotPayload() w edytorze")
    gen_body = editor[gen_start : gen_payload + 400]
    editor_types = set(re.findall(r"\btype:\s*'([a-z_]+)'", gen_body))
    runtime_types = set(re.findall(r'!strcmp\(type,\s*"([a-z_]+)"\)', runtime))
    expected_editor_types = runtime_types - {"number"}
    if editor_types != expected_editor_types:
        only_editor = sorted(editor_types - expected_editor_types)
        only_runtime = sorted(expected_editor_types - editor_types)
        fail(
            "Rozbieżność typów węzłów JSON AST między edytorem a runtime:\n"
            f"tylko w edytorze: {only_editor}\n"
            f"tylko w runtime: {only_runtime}"
        )
    return len(editor_types)


def check_demo_json():
    demo_src = DEMO.read_text(encoding="utf-8")
    match = re.search(r'R"json\((.*?)\)json"', demo_src, re.S)
    if not match:
        fail("Nie znaleziono DEMO_JSON R\"json(...)json\" w include/demo_program.h")
    try:
        parsed = json.loads(match.group(1))
    except json.JSONDecodeError as exc:
        fail(f"DEMO_JSON w include/demo_program.h jest niepoprawnym JSON-em: {exc}")
    if not isinstance(parsed, dict) or not isinstance(parsed.get("loops"), list):
        fail("DEMO_JSON w include/demo_program.h nie ma tablicy loops")


class InlineScriptParser(HTMLParser):
    def __init__(self):
        super().__init__()
        self.in_script = False
        self.buf = []
        self.scripts = []

    def handle_starttag(self, tag, attrs):
        if tag == "script" and "src" not in dict(attrs):
            self.in_script = True
            self.buf = []

    def handle_endtag(self, tag):
        if tag == "script" and self.in_script:
            self.in_script = False
            self.scripts.append("".join(self.buf))

    def handle_data(self, data):
        if self.in_script:
            self.buf.append(data)


def check_inline_js(editor):
    parser = InlineScriptParser()
    parser.feed(editor)
    if not parser.scripts:
        fail("Nie znaleziono żadnego inline <script> w web_editor/index.html")
    node = shutil.which("node")
    if not node:
        return "pominięto (brak node)"
    for script in parser.scripts:
        tmp_path = None
        try:
            with tempfile.NamedTemporaryFile(
                "w", suffix=".js", encoding="utf-8", delete=False
            ) as tmp:
                tmp.write(script)
                tmp_path = tmp.name
            res = subprocess.run(
                [node, "--check", tmp_path],
                capture_output=True,
                text=True,
            )
            if res.returncode != 0:
                fail(f"Błąd składni JS w web_editor/index.html:\n{res.stderr}")
        finally:
            if tmp_path and os.path.exists(tmp_path):
                os.unlink(tmp_path)
    return f"OK ({len(parser.scripts)} inline <script>)"


def check_ble_contract(editor):
    proto = BLE_PROTO.read_text(encoding="utf-8")
    uuid_pairs = [
        ("ATOM_BLE_SERVICE_UUID_STR", "BLE_SVC_UUID"),
        ("ATOM_BLE_RX_UUID_STR", "BLE_RX_UUID"),
        ("ATOM_BLE_TX_UUID_STR", "BLE_TX_UUID"),
        ("ATOM_BLE_LIVE_UUID_STR", "BLE_LIVE_UUID"),
    ]
    for cpp_name, js_name in uuid_pairs:
        m_cpp = re.search(rf'{cpp_name}\s*=\s*"([0-9a-f-]+)"', proto)
        m_js = re.search(rf"{js_name}\s*=\s*'([0-9a-f-]+)'", editor)
        if not m_cpp or not m_js:
            fail(f"Brak definicji UUID {cpp_name} / {js_name}")
        if m_cpp.group(1) != m_js.group(1):
            fail(f"Rozbieżność UUID {cpp_name} ({m_cpp.group(1)}) vs {js_name} ({m_js.group(1)})")

    cpp_ops = {
        name: int(val)
        for name, val in re.findall(r"BLE_OP_([A-Z_]+)\s*=\s*(\d+)", proto)
    }
    js_block = re.search(r"const BLE_OP = \{(.*?)\};", editor, re.S)
    if not js_block:
        fail("Nie znaleziono const BLE_OP w web_editor/index.html")
    js_ops = {
        name: int(val)
        for name, val in re.findall(r"([A-Z_]+):\s*(\d+)", js_block.group(1))
    }
    if cpp_ops != js_ops:
        fail(f"Rozbieżność kodów operacji BLE_OP: firmware={cpp_ops}, edytor={js_ops}")

    for asset in ("manifest.webmanifest", "sw.js", "icon.svg", "icon-192.png", "icon-512.png"):
        if not (WEB_DIR / asset).is_file():
            fail(f"Brak pliku PWA web_editor/{asset}")
    manifest = json.loads((WEB_DIR / "manifest.webmanifest").read_text(encoding="utf-8"))
    if manifest.get("start_url") != "./":
        fail("manifest.webmanifest musi mieć względny start_url './' (pod GitHub Pages)")
    return len(cpp_ops)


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

    ast_count = check_ast_types(editor, runtime)
    check_demo_json()
    ble_ops_count = check_ble_contract(editor)
    js_status = check_inline_js(editor)

    print(
        f"Kontrakt OK: {len(icons_js)} ikon edytora, "
        f"{len(icons_cpp)} bitmap firmware, {len(EXPECTED_COLORS)} kolorów, "
        f"{ast_count} typów AST, {ble_ops_count} komend BLE + PWA OK, DEMO_JSON OK, JS {js_status}"
    )


if __name__ == "__main__":
    main()
