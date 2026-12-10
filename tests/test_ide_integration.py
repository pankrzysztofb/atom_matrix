#!/usr/bin/env python3
"""Lokalne testy integracyjne IDE Atom Studio (Playwright + lokalny Mock Serwer HTTP)."""

from __future__ import annotations

import hashlib
import re
import sys
import unittest
from pathlib import Path
from typing import Any

from playwright.sync_api import Page, sync_playwright

TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from mock_atom_server import DEFAULT_PROGRAM, MockAtomServer  # noqa: E402


class AtomStudioIntegrationTests(unittest.TestCase):
    playwright = None
    browser = None

    @classmethod
    def setUpClass(cls) -> None:
        cls.playwright = sync_playwright().start()
        cls.browser = cls.playwright.chromium.launch(headless=True)

    @classmethod
    def tearDownClass(cls) -> None:
        if cls.browser is not None:
            cls.browser.close()
        if cls.playwright is not None:
            cls.playwright.stop()

    def setUp(self) -> None:
        self.server = MockAtomServer(REPO_ROOT / "web_editor", port=0).start()
        self.context = self.browser.new_context(viewport={"width": 1280, "height": 860})
        self.page = self.context.new_page()
        self.page_errors: list[str] = []
        self.console_errors: list[str] = []
        self.page.on("pageerror", lambda err: self.page_errors.append(str(err)))
        self.page.on(
            "console",
            lambda msg: self.console_errors.append(msg.text)
            if msg.type == "error"
            else None,
        )

    def tearDown(self) -> None:
        self.context.close()
        self.server.stop()

    def _open_ide(self, wait_for_blocks: bool = True) -> Page:
        self.page.goto(self.server.base_url + "/", wait_until="domcontentloaded")
        self.page.wait_for_function("() => Boolean(window.__atomLog && window.generateRobotPayload)")
        if wait_for_blocks:
            self.page.wait_for_function(
                "() => Blockly.getMainWorkspace().getTopBlocks(false).length > 0"
            )
        return self.page

    def _assert_no_js_errors(self) -> None:
        self.assertEqual(self.page_errors, [], f"Uncaught page errors: {self.page_errors}")
        # Przy celowych błędach HTTP przeglądarka może wypisać console.error o Failed to load resource,
        # więc tego helpera używamy tam, gdzie nie wywołujemy celowo błędnych requestów sieciowych.
        self.assertEqual(self.console_errors, [], f"Console errors: {self.console_errors}")

    # ------------------------------------------------------------------
    # 1. Strażnik synchronizacji web_editor/index.html <-> data/index.html
    # ------------------------------------------------------------------
    def test_01_sync_and_littlefs_guard(self) -> None:
        web_index = REPO_ROOT / "web_editor" / "index.html"
        data_dir = REPO_ROOT / "data"
        data_index = data_dir / "index.html"

        self.assertTrue(web_index.is_file(), "Brak web_editor/index.html")
        self.assertTrue(data_index.is_file(), "Brak data/index.html")

        web_bytes = web_index.read_bytes()
        data_bytes = data_index.read_bytes()
        self.assertEqual(
            hashlib.sha256(web_bytes).hexdigest(),
            hashlib.sha256(data_bytes).hexdigest(),
            "web_editor/index.html i data/index.html różnią się!",
        )

        html = web_bytes.decode("utf-8")
        # Edytor musi być w 100% offline — brak zewnętrznych skryptów/stylów/czcionek z CDN.
        external_refs = re.findall(
            r"""(?:src|href|@import)\s*(?:=|\()\s*['"]?https?://[^'">\s)]+""",
            html,
            flags=re.IGNORECASE,
        )
        external_css_urls = re.findall(
            r"""url\(\s*['"]?https?://[^'")\s]+""",
            html,
            flags=re.IGNORECASE,
        )
        self.assertEqual(external_refs, [], f"Wykryto zewnętrzne CDN w HTML: {external_refs}")
        self.assertEqual(external_css_urls, [], f"Wykryto zewnętrzne URL w CSS: {external_css_urls}")

        # Pliki testowe nie mogą trafić do data/ (obrazu LittleFS).
        for forbidden in ("tests", "mock_atom_server.py", "test_ide_integration.py"):
            self.assertFalse((data_dir / forbidden).exists(), f"Niedozwolony plik {forbidden} w data/")

        total_bytes = sum(p.stat().st_size for p in data_dir.rglob("*") if p.is_file())
        littlefs_partition_bytes = 0x160000  # 1 441 792 B (partitions.csv)
        margin_bytes = littlefs_partition_bytes - total_bytes
        self.assertGreater(
            margin_bytes,
            200_000,
            f"Za mało miejsca w partycji LittleFS na /session.log: wolne tylko {margin_bytes} B",
        )

    # ------------------------------------------------------------------
    # 2. Start z programem pobranym z mock-Atoma
    # ------------------------------------------------------------------
    def test_02_startup_with_program_from_mock_atom(self) -> None:
        custom_program = {
            "loops": [
                {
                    "while": {"type": "bool", "value": True},
                    "actions": [
                        {"type": "servo", "channel": 1, "angle": 90},
                        {"type": "matrix", "icon": "ARROW_UP", "color": "BLUE"},
                    ],
                }
            ]
        }
        with self.server.state.lock:
            self.server.state.program_payload = custom_program
            self.server.state.status_payload.update(
                {"voltage": 4.11, "pad": True, "model": "Switch Pro", "padBattery": 82}
            )

        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )
        page.wait_for_function(
            "() => document.getElementById('linkLabel').textContent.includes('4.11 V')"
        )

        payload = page.evaluate("() => window.generateRobotPayload()")
        self.assertEqual(payload, custom_program)

        upload_btn = page.locator("#uploadBtn")
        self.assertTrue(upload_btn.is_disabled())
        self.assertIn("is-clean", upload_btn.get_attribute("class") or "")
        self.assertEqual(page.locator("#uploadBtnText").inner_text(), "WGRANE")

        link_text = page.locator("#linkLabel").inner_text()
        pad_text = page.locator("#padLabel").inner_text()
        self.assertIn("4.11 V", link_text)
        self.assertIn("90%", link_text)
        self.assertIn("Switch PAD", pad_text)
        self.assertIn("82%", pad_text)

        entries = page.evaluate("() => window.__atomLog.entries()")
        events = {(e["cat"], e["event"]) for e in entries}
        self.assertIn(("boot", "init"), events)
        self.assertIn(("program", "loaded"), events)
        self.assertIn(("link", "online"), events)
        self._assert_no_js_errors()

    # ------------------------------------------------------------------
    # 3. Start offline — fallback do programu startowego
    # ------------------------------------------------------------------
    def test_03_startup_offline_fallback_starter_program(self) -> None:
        with self.server.state.lock:
            self.server.state.program_mode = "drop"
            self.server.state.status_mode = "drop"

        page = self._open_ide()
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'program' && e.event === 'starter')"
        )
        page.wait_for_function(
            "() => document.getElementById('linkLabel').textContent === 'Atom: poza siecią'"
        )

        payload = page.evaluate("() => window.generateRobotPayload()")
        self.assertEqual(payload, DEFAULT_PROGRAM)

        upload_btn = page.locator("#uploadBtn")
        self.assertFalse(upload_btn.is_disabled())
        self.assertEqual(page.locator("#uploadBtnText").inner_text(), "WGRAJ DO ROBOTA")
        self.assertEqual(page.locator("#padLabel").inner_text(), "pad: —")

        entries = page.evaluate("() => window.__atomLog.entries()")
        events = {(e["cat"], e["event"]) for e in entries}
        self.assertIn(("program", "starter"), events)
        self.assertIn(("link", "offline"), events)
        self.assertNotIn(("workspace", "change"), events)
        self.assertEqual(self.page_errors, [])

    # ------------------------------------------------------------------
    # 4. Round-trip JSON <-> Blockly (WHILE, IF/ELSE, MAP, zmienne, CHICKEN)
    # ------------------------------------------------------------------
    def test_04_roundtrip_blocks_vars_matrix_and_chicken_lock(self) -> None:
        complex_program: dict[str, Any] = {
            "loops": [
                {
                    "while": {"type": "pad_connected"},
                    "actions": [
                        {
                            "type": "var_set",
                            "name": "speed",
                            "value": {
                                "type": "map",
                                "value": {"type": "axis", "axis": "L↕"},
                                "in": [-512, 511],
                                "out": [-80, 80],
                            },
                        },
                        {
                            "type": "var_change",
                            "name": "speed",
                            "delta": {
                                "type": "arith",
                                "op": "*",
                                "a": {"type": "gyro", "axis": "Y"},
                                "b": {"type": "tick"},
                            },
                        },
                        {
                            "type": "servo",
                            "channel": 2,
                            "angle": {"type": "var", "name": "speed"},
                        },
                        {"type": "motor", "channel": 1, "speed": 100},
                        {
                            "type": "if",
                            "condition": {
                                "type": "compare",
                                "op": ">",
                                "a": {"type": "tilt", "axis": "X"},
                                "b": 15,
                            },
                            "then": [{"type": "matrix", "icon": "CHICKEN", "color": "GREEN"}],
                        },
                    ],
                },
                {
                    "while": {"type": "bool", "value": True},
                    "actions": [
                        {
                            "type": "if_else",
                            "condition": {
                                "type": "logic",
                                "op": "and",
                                "a": {"type": "btn_pressed", "btn": "R1"},
                                "b": {"type": "not", "value": {"type": "atom_pressed"}},
                            },
                            "then": [{"type": "matrix", "icon": "HEART", "color": "RED"}],
                            "else": [{"type": "matrix", "icon": "ARROW_DOWN", "color": "BLUE"}],
                        }
                    ],
                },
            ]
        }
        with self.server.state.lock:
            self.server.state.program_payload = complex_program

        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )

        roundtrip = page.evaluate("() => window.generateRobotPayload()")
        self.assertEqual(roundtrip, complex_program)

        # Weryfikacja FieldVarName, FieldVarGet i blokady koloru CHICKEN
        diag = page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const blocks = ws.getAllBlocks(false);
              const varSet = blocks.find(b => b.type === 'var_set');
              const varGet = blocks.find(b => b.type === 'var_get');
              const chicken = blocks.find(b => b.type === 'atom_matrix_icon' && b.getFieldValue('ICON') === 'CHICKEN');
              const heart = blocks.find(b => b.type === 'atom_matrix_icon' && b.getFieldValue('ICON') === 'HEART');

              const chickenColor = chicken.getField('COLOR');
              const chickenColorLabel = chicken.getField('COLOR_LABEL');
              const chickenLockedBefore = {
                enabled: chickenColor.isEnabled(),
                fieldClass: chickenColor.fieldGroup_ ? chickenColor.fieldGroup_.classList.contains('atom-color-locked') : false,
                labelClass: chickenColorLabel && chickenColorLabel.getSvgRoot() ? chickenColorLabel.getSvgRoot().classList.contains('atom-color-locked') : false,
              };

              const heartColor = heart.getField('COLOR');
              const heartLocked = heartColor.isEnabled();

              // Odblokowanie po zmianie CHICKEN -> HEART i ponowna blokada HEART -> CHICKEN
              chicken.setFieldValue('HEART', 'ICON');
              const unlockedWhenHeart = chickenColor.isEnabled();
              chicken.setFieldValue('CHICKEN', 'ICON');
              const lockedAgain = chickenColor.isEnabled();

              // Strzałka na FieldVarName i opcje w FieldVarGet
              const varNameField = varSet.getField('NAME');
              const varGetField = varGet.getField('NAME');
              const varGetOpts = varGetField.getOptions(false).map(o => o[1]);

              return {
                varSetVal: varSet.getFieldValue('NAME'),
                varGetVal: varGet.getFieldValue('NAME'),
                varNameArrowVisible: Boolean(varNameField.arrow_ && varNameField.arrow_.style.display !== 'none'),
                varGetOpts: varGetOpts,
                chickenLockedBefore: chickenLockedBefore,
                heartEnabled: heartLocked,
                unlockedWhenHeart: unlockedWhenHeart,
                lockedAgain: lockedAgain,
              };
            }"""
        )

        self.assertEqual(diag["varSetVal"], "speed")
        self.assertEqual(diag["varGetVal"], "speed")
        self.assertTrue(diag["varNameArrowVisible"], "Strzałka wyboru istniejącej zmiennej powinna być widoczna")
        self.assertIn("speed", diag["varGetOpts"])
        self.assertFalse(diag["chickenLockedBefore"]["enabled"])
        self.assertTrue(diag["chickenLockedBefore"]["fieldClass"])
        self.assertTrue(diag["chickenLockedBefore"]["labelClass"])
        self.assertTrue(diag["heartEnabled"])
        self.assertTrue(diag["unlockedWhenHeart"])
        self.assertFalse(diag["lockedAgain"])

        # Zmiana nazwy zmiennej przez Blockly -> aktualizacja payloadu i log workspace.change
        page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const varSet = ws.getAllBlocks(false).find(b => b.type === 'var_set');
              varSet.setFieldValue('moc', 'NAME');
            }"""
        )
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'workspace' && e.event === 'change')"
        )
        updated = page.evaluate("() => window.generateRobotPayload()")
        self.assertEqual(updated["loops"][0]["actions"][0]["name"], "moc")
        self._assert_no_js_errors()

    # ------------------------------------------------------------------
    # 5. Udany upload -> WGRANE, dokładnie jeden POST i wpis w __atomLog
    # ------------------------------------------------------------------
    def test_05_successful_upload_single_post_and_logs(self) -> None:
        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )

        # Zmieniamy kolor pierwszej ikony na BLUE, aby odblokować WGRAJ DO ROBOTA
        page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const mat = ws.getAllBlocks(false).find(b => b.type === 'atom_matrix_icon');
              mat.setFieldValue('BLUE', 'COLOR');
            }"""
        )
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRAJ DO ROBOTA'"
        )
        self.assertFalse(page.locator("#uploadBtn").is_disabled())

        with self.server.state.lock:
            self.server.state.upload_requests.clear()

        expected_payload = page.evaluate("() => window.generateRobotPayload()")
        page.click("#uploadBtn")

        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )
        page.wait_for_function(
            "() => document.getElementById('toast').classList.contains('show')"
        )

        toast_classes = page.locator("#toast").get_attribute("class") or ""
        self.assertNotIn("is-error", toast_classes)
        self.assertNotIn("is-warn", toast_classes)
        self.assertIn("Zapisano trwale", page.locator("#toastTitle").inner_text())
        self.assertTrue(page.locator("#uploadBtn").is_disabled())
        self.assertIn("is-clean", page.locator("#uploadBtn").get_attribute("class") or "")

        with self.server.state.lock:
            reqs = list(self.server.state.upload_requests)
            stored = self.server.state.program_payload

        self.assertEqual(len(reqs), 1, f"Oczekiwano dokładnie 1 żądania POST /api/upload, było {len(reqs)}")
        self.assertEqual(reqs[0]["json"], expected_payload)
        self.assertEqual(stored, expected_payload)

        entries = page.evaluate("() => window.__atomLog.entries()")
        self.assertTrue(any(e["cat"] == "upload" and e["event"] == "start" for e in entries))
        self.assertTrue(
            any(
                e["cat"] == "http"
                and e["event"] == "res"
                and (e.get("detail") or {}).get("path") == "/api/upload"
                and (e.get("detail") or {}).get("status") == 200
                for e in entries
            )
        )
        self.assertTrue(any(e["cat"] == "upload" and e["event"] == "ok" for e in entries))
        self._assert_no_js_errors()

    # ------------------------------------------------------------------
    # 6. Symulacja błędów z mock-Atoma: 507, 500, 413 too_big, timeout, drop
    # ------------------------------------------------------------------
    def test_06_upload_error_simulations_500_507_413_and_timeout(self) -> None:
        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )

        # Wprowadzamy zmianę na płótnie
        page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const mat = ws.getAllBlocks(false).find(b => b.type === 'atom_matrix_icon');
              mat.setFieldValue('PURPLE', 'COLOR');
            }"""
        )
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRAJ DO ROBOTA'"
        )

        # 6A: 507 no_space (błąd zapisu flash)
        with self.server.state.lock:
            self.server.state.upload_mode = "err_507"
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.status === 507)"
        )
        self.assertIn("is-error", page.locator("#toast").get_attribute("class") or "")
        self.assertIn("NIE zapisano", page.locator("#toastTitle").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())
        self.assertIn("TYLKO W RAM", page.locator("#uploadBtnText").inner_text())

        # 6B: 500 rename_failed
        with self.server.state.lock:
            self.server.state.upload_mode = "err_500"
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.status === 500)"
        )
        self.assertIn("is-error", page.locator("#toast").get_attribute("class") or "")
        self.assertIn("NIE zapisano", page.locator("#toastTitle").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())

        # 6C: serwerowe 413 too_big
        with self.server.state.lock:
            self.server.state.upload_mode = "err_413"
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.status === 413)"
        )
        self.assertIn("is-error", page.locator("#toast").get_attribute("class") or "")
        self.assertIn("Za duży program", page.locator("#toastTitle").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())

        # 6D: Timeout sieci
        with self.server.state.lock:
            self.server.state.upload_mode = "timeout"
            self.server.state.upload_delay_s = 0.8
        page.evaluate("() => { window.__ATOM_FETCH_TIMEOUT_MS = 250; }")
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.kind === 'timeout')"
        )
        self.assertIn("is-error", page.locator("#toast").get_attribute("class") or "")
        self.assertIn("Brak połączenia", page.locator("#toastTitle").inner_text())
        self.assertIn("przekroczono czas", page.locator("#toastSub").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())

        # 6E: Zerwanie sieci (drop)
        with self.server.state.lock:
            self.server.state.upload_mode = "drop"
            self.server.state.upload_delay_s = 0.0
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.kind === 'network')"
        )
        self.assertIn("is-error", page.locator("#toast").get_attribute("class") or "")
        self.assertIn("Brak połączenia", page.locator("#toastTitle").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())

        # 6F: Lokalna blokada payloadu > 12000 B w IDE
        page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const mat = ws.getAllBlocks(false).find(b => b.type === 'atom_matrix_icon');
              let prev = mat;
              Blockly.Events.disable();
              try {
                for (let i = 0; i < 260; i++) {
                  const b = ws.newBlock('atom_matrix_icon');
                  b.setFieldValue('HEART', 'ICON');
                  b.setFieldValue('RED', 'COLOR');
                  b.initSvg();
                  prev.nextConnection.connect(b.previousConnection);
                  prev = b;
                }
              } finally {
                Blockly.Events.enable();
              }
              ws.render();
            }"""
        )
        big_len = page.evaluate("() => JSON.stringify(window.generateRobotPayload()).length")
        self.assertGreater(big_len, 12000)
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => window.__atomLog.entries().some(e => e.cat === 'upload' && e.event === 'err' && e.detail && e.detail.kind === 'too_big')"
        )
        self.assertIn("Za duży program", page.locator("#toastTitle").inner_text())
        self.assertFalse(page.locator("#uploadBtn").is_disabled())
        self.assertEqual(self.page_errors, [])

    # ------------------------------------------------------------------
    # 7. Modal diagnostyczny łączący logi przeglądarki z GET /api/log
    # ------------------------------------------------------------------
    def test_07_diagnostic_modal_merges_browser_and_atom_logs(self) -> None:
        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )

        # Zmiana + upload, żeby pojawiły się wpisy i po stronie IDE, i po stronie mock-Atoma
        page.evaluate(
            """() => {
              const ws = Blockly.getMainWorkspace();
              const mat = ws.getAllBlocks(false).find(b => b.type === 'atom_matrix_icon');
              mat.setFieldValue('YELLOW', 'COLOR');
            }"""
        )
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRAJ DO ROBOTA'"
        )
        page.click("#uploadBtn")
        page.wait_for_function(
            "() => document.getElementById('uploadBtnText').textContent === 'WGRANE'"
        )

        page.click("#diagBtn")
        diag_modal = page.locator("#diagModal")
        diag_modal.wait_for(state="visible")
        self.assertIsNone(diag_modal.get_attribute("role"))
        self.assertIsNone(diag_modal.get_attribute("aria-modal"))
        self.assertIsNotNone(diag_modal.get_attribute("open"))

        page.wait_for_function(
            "() => document.getElementById('diagContent').textContent.includes('SAVE_OK')"
        )
        all_text = page.locator("#diagContent").inner_text()
        self.assertIn("=== LOGI PRZEGLĄDARKI", all_text)
        self.assertIn("upload.ok", all_text)
        self.assertIn("=== SYSTEM (/session.log) ===", all_text)
        self.assertIn("BOOT rst=POWERON", all_text)
        self.assertIn("SAVE_OK", all_text)

        # Przełączanie zakładek (oraz atrybuty ARIA role="tab" / aria-selected)
        self.assertEqual(page.locator('[data-diag-tab="all"]').get_attribute("role"), "tab")
        self.assertEqual(page.locator('[data-diag-tab="all"]').get_attribute("aria-selected"), "true")
        page.click('[data-diag-tab="browser"]')
        self.assertEqual(page.locator('[data-diag-tab="browser"]').get_attribute("aria-selected"), "true")
        self.assertEqual(page.locator('[data-diag-tab="all"]').get_attribute("aria-selected"), "false")
        browser_only = page.locator("#diagContent").inner_text()
        self.assertIn("=== LOGI PRZEGLĄDARKI", browser_only)
        self.assertNotIn("=== SYSTEM (/session.log) ===", browser_only)

        page.click('[data-diag-tab="atom"]')
        atom_only = page.locator("#diagContent").inner_text()
        self.assertIn("=== SYSTEM (/session.log) ===", atom_only)
        self.assertNotIn("=== LOGI PRZEGLĄDARKI", atom_only)

        page.click('[data-diag-tab="all"]')
        # Zamknięcie przyciskiem Zamknij (weryfikacja natywnego <dialog>.close())
        page.locator("#diagModal .modal-actions button", has_text="Zamknij").click()
        page.wait_for_function("() => !document.getElementById('diagModal').open")
        self._assert_no_js_errors()

    # ------------------------------------------------------------------
    # 8. Przełączenia statusu połączenia (online -> offline -> online + pad)
    # ------------------------------------------------------------------
    def test_08_connection_status_transitions(self) -> None:
        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('linkLabel').textContent.includes('4.06 V')"
        )
        self.assertEqual(page.locator("#padLabel").inner_text(), "pad szuka")

        # Offline
        with self.server.state.lock:
            self.server.state.status_mode = "drop"
        page.wait_for_function(
            "() => document.getElementById('linkLabel').textContent === 'Atom: poza siecią'",
            timeout=6000,
        )
        self.assertEqual(page.locator("#padLabel").inner_text(), "pad: —")

        # Powrót online z podłączonym padem
        with self.server.state.lock:
            self.server.state.status_mode = "ok"
            self.server.state.status_payload.update(
                {"pad": True, "model": "8BitDo Lite 2", "padBattery": 75}
            )
        page.wait_for_function(
            "() => document.getElementById('padLabel').textContent.includes('8BitDo Lite 2')",
            timeout=6000,
        )
        self.assertIn("75%", page.locator("#padLabel").inner_text())

        entries = page.evaluate("() => window.__atomLog.entries()")
        link_events = [e["event"] for e in entries if e["cat"] == "link"]
        self.assertGreaterEqual(link_events.count("online"), 2)
        self.assertIn("offline", link_events)
        self.assertIn("pad", link_events)
        self.assertEqual(self.page_errors, [])

    # ------------------------------------------------------------------
    # 9. Remapowanie przycisków pada: drag & drop, tap-tap, A⇄B/X⇄Y i pamięć per pad
    # ------------------------------------------------------------------
    def test_09_pad_button_remap_drag_drop_abxy_and_per_pad_memory(self) -> None:
        mac_8bitdo = "E4:17:D8:11:22:33"
        mac_switch = "AA:BB:CC:DD:EE:FF"
        with self.server.state.lock:
            self.server.state.status_payload.update(
                {
                    "pad": True,
                    "model": "8BitDo Lite 2",
                    "padId": mac_8bitdo,
                    "padBattery": 80,
                }
            )

        page = self._open_ide()
        page.wait_for_function(
            "() => document.getElementById('padLabel').textContent.includes('8BitDo Lite 2')"
        )

        # Otwórz podgląd pada i włącz tryb zamiany
        page.click("#chipPad")
        page.locator("#padPopover").wait_for(state="visible")
        remap_btn = page.locator("#padRemapToggleBtn")
        self.assertFalse(remap_btn.is_disabled())
        remap_btn.click()
        self.assertEqual(remap_btn.get_attribute("aria-pressed"), "true")
        page.locator("#padRemapBar").wait_for(state="visible")

        # 9A. Drag & drop: przeciągnij slot 0 (A) na slot 1 (B)
        slot0 = page.locator('[data-pad-slot="0"]')
        slot1 = page.locator('[data-pad-slot="1"]')
        self.assertEqual(slot0.inner_text(), "A")
        self.assertEqual(slot1.inner_text(), "B")
        box0 = slot0.bounding_box()
        box1 = slot1.bounding_box()
        assert box0 is not None and box1 is not None
        page.mouse.move(box0["x"] + box0["width"] / 2, box0["y"] + box0["height"] / 2)
        page.mouse.down()
        page.mouse.move(box1["x"] + box1["width"] / 2, box1["y"] + box1["height"] / 2, steps=8)
        page.mouse.up()

        page.wait_for_function(
            "() => document.querySelector('[data-pad-slot=\"1\"]').textContent === 'A'"
        )
        self.assertEqual(slot0.inner_text(), "B")
        self.assertEqual(slot1.inner_text(), "A")
        self.assertEqual(slot1.get_attribute("data-pad-btn"), "A")
        page.wait_for_function(
            "() => document.getElementById('padRemapState').textContent === 'Zapisano w Atomie'"
        )
        with self.server.state.lock:
            self.assertEqual(
                self.server.state.pad_maps.get(mac_8bitdo),
                [1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11],
            )

        # 9B. Klik-klik: zamień slot 2 (X) ze slotem 3 (Y)
        page.locator('[data-pad-slot="2"]').click()
        self.assertIn("is-selected", page.locator('[data-pad-slot="2"]').get_attribute("class") or "")
        page.locator('[data-pad-slot="3"]').click()
        page.wait_for_function(
            "() => document.querySelector('[data-pad-slot=\"3\"]').textContent === 'X'"
        )
        self.assertEqual(page.locator('[data-pad-slot="2"]').inner_text(), "Y")
        page.wait_for_function(
            "() => window.__atomLog.entries().filter(e => e.cat === 'pad' && e.event === 'remap').length >= 2"
        )
        with self.server.state.lock:
            self.assertEqual(
                self.server.state.pad_maps.get(mac_8bitdo),
                [1, 0, 3, 2, 4, 5, 6, 7, 8, 9, 10, 11],
            )

        # 9C. Przełączenie na inny pad (Switch Pro) pokazuje jego domyślny układ, bez psucia 8BitDo
        with self.server.state.lock:
            self.server.state.status_payload.update(
                {"pad": True, "model": "Switch Pro", "padId": mac_switch, "padBattery": 95}
            )
        page.wait_for_function(
            "() => document.getElementById('padLabel').textContent.includes('Switch PAD')",
            timeout=6000,
        )
        self.assertEqual(slot0.inner_text(), "A")
        self.assertEqual(slot1.inner_text(), "B")
        self.assertTrue(page.locator("#padMapBadge").is_hidden())

        # Powrót na 8BitDo -> jego zapisany układ wraca automatycznie
        with self.server.state.lock:
            self.server.state.status_payload.update(
                {"pad": True, "model": "8BitDo Lite 2", "padId": mac_8bitdo, "padBattery": 80}
            )
        page.wait_for_function(
            "() => document.querySelector('[data-pad-slot=\"1\"]').textContent === 'A'",
            timeout=6000,
        )
        self.assertEqual(slot0.inner_text(), "B")
        self.assertEqual(page.locator('[data-pad-slot="3"]').inner_text(), "X")
        self.assertFalse(page.locator("#padMapBadge").is_hidden())

        # 9D. Reset przywraca domyślny układ, a skrót A⇄B · X⇄Y ponownie odwraca wszystkie 4 przyciski
        remap_btn.click()
        page.click("#padResetMapBtn")
        page.wait_for_function(
            "() => document.querySelector('[data-pad-slot=\"0\"]').textContent === 'A'"
        )
        with self.server.state.lock:
            self.assertNotIn(mac_8bitdo, self.server.state.pad_maps)

        page.click("#padSwapAbxyBtn")
        page.wait_for_function(
            "() => document.querySelector('[data-pad-slot=\"1\"]').textContent === 'A' && "
            "document.querySelector('[data-pad-slot=\"3\"]').textContent === 'X'"
        )
        with self.server.state.lock:
            self.assertEqual(
                self.server.state.pad_maps.get(mac_8bitdo),
                [1, 0, 3, 2, 4, 5, 6, 7, 8, 9, 10, 11],
            )

        self._assert_no_js_errors()

    # ------------------------------------------------------------------
    # 10. Transport BLE GATT (Web Bluetooth): Połącz, status, program,
    #     Live View, upload wielopaczkowy, remapowanie, logi, Rozłącz
    # ------------------------------------------------------------------
    def test_10_ble_gatt_end_to_end_connect_upload_live_disconnect(self) -> None:
        page = self.page
        # Wstrzyknij kompletny mock Web Bluetooth mówiący binarnym protokołem Atom Studio BLE GATT
        # oraz wyłącz fallback HTTP (__ATOM_HOSTS = []), jak na GitHub Pages.
        page.add_init_script(
            """
            window.__ATOM_HOSTS = [];
            (function () {
              const SVC_UUID = 'a70a0001-570d-4a70-8b01-000000000001';
              const RX_UUID  = 'a70a0002-570d-4a70-8b01-000000000001';
              const TX_UUID  = 'a70a0003-570d-4a70-8b01-000000000001';
              const LIVE_UUID = 'a70a0004-570d-4a70-8b01-000000000001';
              const enc = new TextEncoder();
              const dec = new TextDecoder();

              const mock = {
                connected: false,
                disconnectedCount: 0,
                uploads: [],
                padMaps: {},
                liveSubscribed: false,
                liveWantsImu: false,
                lastWriteChunkSize: 0,
                programJson: JSON.stringify({
                  loops: [{ while: { type: 'bool', value: true }, actions: [{ type: 'matrix', icon: 'SMILE', color: 'GREEN' }] }]
                }),
                padMac: 'AA:BB:CC:DD:EE:01',
                txListeners: [],
                liveListeners: [],
                discListeners: []
              };
              window.__mockBle = mock;

              function emitNotify(listeners, bytes) {
                const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
                const ev = { target: { value: dv } };
                listeners.slice().forEach(fn => fn(ev));
              }

              function sendRpcResponse(reqId, op, status, text, maxChunk) {
                const payload = enc.encode(text);
                const total = payload.length;
                const firstTake = Math.min(total, maxChunk - 8);
                const p0 = new Uint8Array(8 + firstTake);
                p0[0] = 0x01 | (firstTake === total ? 0x02 : 0);
                p0[1] = reqId;
                p0[2] = op;
                p0[3] = 0;
                p0[4] = status & 0xff;
                p0[5] = (status >> 8) & 0xff;
                p0[6] = total & 0xff;
                p0[7] = (total >> 8) & 0xff;
                if (firstTake > 0) p0.set(payload.subarray(0, firstTake), 8);
                emitNotify(mock.txListeners, p0);

                let off = firstTake;
                let seq = 1;
                while (off < total) {
                  const take = Math.min(total - off, maxChunk - 4);
                  const pkt = new Uint8Array(4 + take);
                  pkt[0] = (off + take === total) ? 0x02 : 0;
                  pkt[1] = reqId;
                  pkt[2] = op;
                  pkt[3] = seq & 0xff;
                  pkt.set(payload.subarray(off, off + take), 4);
                  emitNotify(mock.txListeners, pkt);
                  off += take;
                  seq = (seq + 1) & 0xff;
                }
              }

              mock.pushLiveFrame = function (obj, maxChunk) {
                if (!mock.connected || !mock.liveSubscribed) return;
                const payload = enc.encode(JSON.stringify(obj));
                const cap = (maxChunk || 40) - 3;
                const total = Math.max(1, Math.ceil(payload.length / cap));
                for (let idx = 0; idx < total; idx++) {
                  const slice = payload.subarray(idx * cap, (idx + 1) * cap);
                  const pkt = new Uint8Array(3 + slice.length);
                  pkt[0] = 7;
                  pkt[1] = idx;
                  pkt[2] = total;
                  pkt.set(slice, 3);
                  emitNotify(mock.liveListeners, pkt);
                }
              };

              let rxAsm = null;

              const rxChar = {
                uuid: RX_UUID,
                async writeValueWithResponse(buf) {
                  const bytes = buf instanceof Uint8Array ? buf : new Uint8Array(buf.buffer || buf);
                  mock.lastWriteChunkSize = Math.max(mock.lastWriteChunkSize, bytes.length);
                  const flags = bytes[0], reqId = bytes[1], op = bytes[2], seq = bytes[3];
                  if (flags & 0x01) {
                    const param = bytes[4] | (bytes[5] << 8);
                    const total = bytes[6] | (bytes[7] << 8);
                    const out = new Uint8Array(total);
                    out.set(bytes.subarray(8), 0);
                    rxAsm = { reqId, op, param, total, got: bytes.length - 8, buf: out };
                  } else {
                    rxAsm.buf.set(bytes.subarray(4), rxAsm.got);
                    rxAsm.got += bytes.length - 4;
                  }
                  if (flags & 0x02) {
                    const req = rxAsm;
                    rxAsm = null;
                    const body = req.total > 0 ? dec.decode(req.buf) : '';
                    setTimeout(() => {
                      if (!mock.connected) return;
                      if (req.op === 1) {
                        const padMap = mock.padMaps[mock.padMac] || [0,1,2,3,4,5,6,7,8,9,10,11];
                        sendRpcResponse(req.reqId, req.op, 200, JSON.stringify({
                          pad: true, model: '8BitDo Lite 2', padId: mock.padMac, padMap,
                          padBattery: 88, voltage: 4.18, current: 0.35, charging: true,
                          switchHint: null, motion: true, imu: true, tilt: [0,0,0],
                          transport: 'ble', bleName: 'Atom-AB92', bleMtu: 185, protoVersion: 1,
                          ip: null, boot: 12, nvsFree: 400, fsOk: true, fsTotal: 1441792, fsFree: 1200000,
                          progSaved: true, progBytes: mock.programJson.length, progHash: '11223344',
                          savedBytes: mock.programJson.length, savedHash: '11223344',
                          livePort: 0, liveBle: true
                        }), 40);
                      } else if (req.op === 2) {
                        sendRpcResponse(req.reqId, req.op, 200, mock.programJson, 40);
                      } else if (req.op === 3) {
                        mock.uploads.push(body);
                        mock.programJson = body;
                        sendRpcResponse(req.reqId, req.op, 200, JSON.stringify({
                          ok: true, runningInRam: true, saved: true,
                          bytes: body.length, hash: 'aabbccdd', fsFree: 1190000
                        }), 40);
                      } else if (req.op === 4) {
                        sendRpcResponse(req.reqId, req.op, 200, '#12 100 BOOT ble\\n#12 200 BLE on', 20);
                      } else if (req.op === 7) {
                        const parsed = JSON.parse(body);
                        const map = parsed.reset ? [0,1,2,3,4,5,6,7,8,9,10,11] : parsed.map;
                        mock.padMaps[parsed.padId || mock.padMac] = map;
                        sendRpcResponse(req.reqId, req.op, 200, JSON.stringify({
                          ok: true, saved: true, padId: parsed.padId || mock.padMac,
                          map, custom: !parsed.reset, savedCount: 1
                        }), 40);
                      } else if (req.op === 8) {
                        mock.liveWantsImu = !!(req.param & 1);
                        sendRpcResponse(req.reqId, req.op, 200, '{"ok":true}', 20);
                        mock.pushLiveFrame({
                          pad: 1, b: 1, bl: 1, ab: 0, abl: 0, ax: [256, 0, 0, 0], tk: 0.01,
                          sv: [90, -1, -1, -1], m: [50, 0], mx: ['HEART', 'RED'], h: '11223344', v: {}
                        }, 36);
                      }
                    }, 5);
                  }
                }
              };

              const txChar = {
                uuid: TX_UUID,
                addEventListener(ev, fn) { if (ev === 'characteristicvaluechanged') mock.txListeners.push(fn); },
                removeEventListener(ev, fn) { mock.txListeners = mock.txListeners.filter(x => x !== fn); },
                async startNotifications() {},
                async stopNotifications() {}
              };

              const liveChar = {
                uuid: LIVE_UUID,
                addEventListener(ev, fn) { if (ev === 'characteristicvaluechanged') mock.liveListeners.push(fn); },
                removeEventListener(ev, fn) { mock.liveListeners = mock.liveListeners.filter(x => x !== fn); },
                async startNotifications() { mock.liveSubscribed = true; },
                async stopNotifications() { mock.liveSubscribed = false; }
              };

              const service = {
                async getCharacteristic(u) {
                  if (u === RX_UUID) return rxChar;
                  if (u === TX_UUID) return txChar;
                  if (u === LIVE_UUID) return liveChar;
                  throw new Error('Unknown char ' + u);
                }
              };

              const device = {
                name: 'Atom-AB92',
                addEventListener(ev, fn) { if (ev === 'gattserverdisconnected') mock.discListeners.push(fn); },
                removeEventListener(ev, fn) { mock.discListeners = mock.discListeners.filter(x => x !== fn); },
                gatt: {
                  get connected() { return mock.connected; },
                  async connect() { mock.connected = true; return { async getPrimaryService(u) { if (u !== SVC_UUID) throw new Error('bad svc'); return service; } }; },
                  disconnect() {
                    if (!mock.connected) return;
                    mock.connected = false;
                    mock.disconnectedCount++;
                    mock.discListeners.slice().forEach(fn => fn());
                  }
                }
              };

              Object.defineProperty(navigator, 'bluetooth', {
                configurable: true,
                value: {
                  async requestDevice(opts) {
                    if (!opts || !opts.filters || opts.filters[0].services[0] !== SVC_UUID) {
                      throw new Error('Wrong BLE service filter');
                    }
                    return device;
                  }
                }
              });
            })();
            """
        )

        self._open_ide()

        # Przed połączeniem: tryb BLE (bez HTTP) pokazuje „Atom: kliknij Połącz” i przycisk „Połącz z Atomem”.
        page.wait_for_function(
            "() => document.getElementById('bleBtnText').textContent === 'Połącz z Atomem'"
        )
        self.assertEqual(page.locator("#linkLabel").inner_text(), "Atom: kliknij Połącz")

        # Kliknij „Połącz” -> łączy przez BLE, aktualizuje HUD, przełącza przycisk na „Rozłącz”.
        page.click("#bleBtn")
        page.wait_for_function(
            "() => document.getElementById('bleBtnText').textContent === 'Rozłącz' && "
            "document.getElementById('linkLabel').textContent.includes('Atom-AB92')"
        )
        self.assertIn("4.18 V", page.locator("#linkLabel").inner_text())
        self.assertIn("8BitDo Lite 2", page.locator("#padLabel").inner_text())

        # Live View po BLE (wielopaczkowe powiadomienia LIVE_TX) wyświetla stan robota.
        page.wait_for_function(
            "() => !document.getElementById('chipMatrix').classList.contains('is-hidden')"
        )
        self.assertIn("SV1 90°", page.locator("#hudMatrixMeta").inner_text())

        # Upload programu po BLE (wielopaczkowy zapis CMD_RX z wykorzystaniem wynegocjowanego MTU).
        page.evaluate(
            """
            () => {
              const ws = Blockly.getMainWorkspace();
              const b = ws.newBlock('atom_matrix_icon');
              b.setFieldValue('HEART', 'ICON');
              b.setFieldValue('RED', 'COLOR');
              b.initSvg(); b.render();
              const loop = ws.getTopBlocks(false)[0];
              const body = loop.getInputTargetBlock('DO');
              if (body && body.nextConnection) body.nextConnection.connect(b.previousConnection);
            }
            """
        )
        page.click("#uploadBtn")
        page.wait_for_function("() => window.__mockBle.uploads.length === 1")
        self.assertGreater(page.evaluate("() => window.__mockBle.lastWriteChunkSize"), 20)

        # Remapowanie przycisku po BLE.
        page.click("#chipPad")
        page.click("#padRemapToggleBtn")
        page.click("#padSwapAbxyBtn")
        page.wait_for_function(
            "() => window.__mockBle.padMaps['AA:BB:CC:DD:EE:01'] && "
            "window.__mockBle.padMaps['AA:BB:CC:DD:EE:01'][0] === 1"
        )
        page.click("#chipPad")

        # Pobranie logów Atoma po BLE (wielopaczkowy RSP_TX z MTU 20 B).
        page.click("#diagBtn")
        page.wait_for_function(
            "() => document.getElementById('diagContent').textContent.includes('BOOT ble')"
        )
        page.click("#diagModal .icon-btn")

        # Przycisk „Rozłącz” rozłącza GATT i wraca do „Połącz z Atomem”.
        page.click("#bleBtn")
        page.wait_for_function(
            "() => document.getElementById('bleBtnText').textContent === 'Połącz z Atomem' && "
            "window.__mockBle.disconnectedCount === 1"
        )
        self.assertEqual(page.locator("#linkLabel").inner_text(), "Atom: rozłączono")

        self._assert_no_js_errors()


if __name__ == "__main__":
    unittest.main(verbosity=2)
