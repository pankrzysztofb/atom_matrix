#!/usr/bin/env python3
"""Lokalny serwer HTTP udający M5Atom Matrix (Atom Studio) do testów i pracy offline."""

from __future__ import annotations

import argparse
import copy
import http.server
import json
import mimetypes
import socket
import threading
import time
from pathlib import Path
from typing import Any
from urllib.parse import unquote, urlparse

DEFAULT_PROGRAM: dict[str, Any] = {
    "loops": [
        {
            "while": {"type": "bool", "value": True},
            "actions": [
                {
                    "type": "if_else",
                    "condition": {"type": "atom_pressed"},
                    "then": [{"type": "matrix", "icon": "HEART", "color": "RED"}],
                    "else": [{"type": "matrix", "icon": "DOT", "color": "GREEN"}],
                }
            ],
        }
    ]
}

def fnv1a_hex(data: bytes) -> str:
    h = 0x811C9DC5
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return f"{h:08x}"


DEFAULT_PAD_MAP: list[int] = list(range(12))

DEFAULT_STATUS: dict[str, Any] = {
    "pad": False,
    "model": None,
    "padId": None,
    "padBattery": None,
    "voltage": 4.06,
    "current": -0.145,
    "charging": False,
    "switchHint": None,
    "motion": True,
    "imu": True,
    "tilt": [0.4, -1.2, 2.0],
    "ssid": "Atom-Studio",
    "ip": "192.168.1.50",
    "boot": 7,
    "nvsFree": 580,
    "fsOk": True,
    "fsTotal": 1441792,
    "fsFree": 350000,
    "progSaved": True,
}


def is_valid_pad_map(candidate: Any) -> bool:
    return (
        isinstance(candidate, list)
        and len(candidate) == 12
        and all(isinstance(v, int) and not isinstance(v, bool) for v in candidate)
        and sorted(candidate) == DEFAULT_PAD_MAP
    )


class MockAtomState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.reset()

    def reset(self) -> None:
        with self.lock:
            self.status_mode = "ok"
            self.status_payload = copy.deepcopy(DEFAULT_STATUS)
            self.program_mode = "ok"
            self.program_payload: dict[str, Any] = copy.deepcopy(DEFAULT_PROGRAM)
            self.upload_mode = "ok"
            self.upload_delay_s = 0.0
            self.upload_requests: list[dict[str, Any]] = []
            self.pad_maps: dict[str, list[int]] = {}
            self.padmap_requests: list[dict[str, Any]] = []
            self.padmap_mode = "ok"
            self.live_payload: dict[str, Any] = {
                "pad": 0,
                "b": 0,
                "bl": 0,
                "ab": 0,
                "abl": 0,
                "ax": [0, 0, 0, 0],
                "tk": 0.01,
                "sv": [-1, -1, -1, -1],
                "m": [0, 0],
                "mx": ["DOT", "GREEN"],
                "h": "",
                "v": {},
            }
            self.log_requests = 0
            self.btforget_requests = 0
            self.system_log_lines = [
                "#7 18 BOOT rst=POWERON(1) hw=1/1/1",
                "#7 22 FS ok=1 free=350000/1441792 nvs_free=580",
                "#7 27 WIFI ap 192.168.4.1",
                "#7 35 LOAD saved len=198 loops=1 nvs_free=580",
            ]
            self.tele_log_lines = [
                "#7 1240 SERVO 1 90",
                "#7 1290 BTN A down",
                "#7 1360 BTN A up",
            ]


class MockAtomHandler(http.server.BaseHTTPRequestHandler):
    server_version = "AtomStudioMock/1.0"

    @property
    def atom_state(self) -> MockAtomState:
        return self.server.atom_state  # type: ignore[attr-defined]

    @property
    def web_root(self) -> Path:
        return self.server.web_root  # type: ignore[attr-defined]

    def log_message(self, format: str, *args: Any) -> None:
        if getattr(self.server, "verbose", False):
            super().log_message(format, *args)

    def _add_cors(self) -> None:
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def _send_bytes(self, code: int, content_type: str, data: bytes) -> None:
        try:
            self.send_response(code)
            self._add_cors()
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            if data:
                self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True

    def _send_json(self, code: int, obj: Any) -> None:
        data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self._send_bytes(code, "application/json; charset=utf-8", data)

    def _drop_socket(self) -> None:
        self.close_connection = True
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.connection.close()
        except OSError:
            pass

    def do_OPTIONS(self) -> None:
        self.send_response(204)
        self._add_cors()
        self.end_headers()

    def do_GET(self) -> None:
        path = urlparse(self.path).path

        if path == "/api/status":
            with self.atom_state.lock:
                mode = self.atom_state.status_mode
                payload = copy.deepcopy(self.atom_state.status_payload)
                pad_on = bool(payload.get("pad"))
                pad_id = payload.get("padId") if pad_on else None
                payload["padId"] = pad_id
                if pad_on and isinstance(pad_id, str) and pad_id in self.atom_state.pad_maps:
                    payload["padMap"] = list(self.atom_state.pad_maps[pad_id])
                else:
                    payload["padMap"] = list(DEFAULT_PAD_MAP)
                compact = json.dumps(
                    self.atom_state.program_payload,
                    separators=(",", ":"),
                    ensure_ascii=False,
                ).encode("utf-8")
                prog_hash = fnv1a_hex(compact)
                payload.setdefault("progBytes", len(compact))
                payload.setdefault("progHash", prog_hash)
                if payload.get("progSaved", True):
                    payload.setdefault("savedBytes", len(compact))
                    payload.setdefault("savedHash", prog_hash)
                else:
                    payload.setdefault("savedBytes", 0)
                    payload.setdefault("savedHash", None)
            if mode == "drop":
                self._drop_socket()
                return
            if mode == "err_500":
                self._send_json(500, {"ok": False, "error": "status_fail"})
                return
            self._send_json(200, payload)
            return

        if path == "/api/live":
            with self.atom_state.lock:
                live = copy.deepcopy(self.atom_state.live_payload)
                compact = json.dumps(
                    self.atom_state.program_payload,
                    separators=(",", ":"),
                    ensure_ascii=False,
                ).encode("utf-8")
                if not live.get("h"):
                    live["h"] = fnv1a_hex(compact)
            self._send_json(200, live)
            return

        if path == "/api/padmap":
            with self.atom_state.lock:
                pad_on = bool(self.atom_state.status_payload.get("pad"))
                pad_id = self.atom_state.status_payload.get("padId") if pad_on else None
                model = self.atom_state.status_payload.get("model") if pad_on else None
                cur_map = (
                    list(self.atom_state.pad_maps[pad_id])
                    if (pad_id and pad_id in self.atom_state.pad_maps)
                    else list(DEFAULT_PAD_MAP)
                )
                saved_count = len(self.atom_state.pad_maps)
            self._send_json(
                200,
                {
                    "ok": True,
                    "pad": pad_on,
                    "padId": pad_id,
                    "model": model,
                    "map": cur_map,
                    "custom": cur_map != DEFAULT_PAD_MAP,
                    "savedCount": saved_count,
                },
            )
            return

        if path == "/api/program":
            with self.atom_state.lock:
                mode = self.atom_state.program_mode
                payload = copy.deepcopy(self.atom_state.program_payload)
            if mode == "drop":
                self._drop_socket()
                return
            if mode == "err_503":
                self._send_json(503, {"ok": False, "error": "offline"})
                return
            if mode == "bad_json":
                self._send_bytes(200, "application/json", b"{corrupt")
                return
            self._send_json(200, payload)
            return

        if path == "/api/log":
            with self.atom_state.lock:
                self.atom_state.log_requests += 1
                sys_lines = list(self.atom_state.system_log_lines)
                tele_lines = list(self.atom_state.tele_log_lines)
            parts = ["=== SYSTEM (/session.log) ==="]
            parts.extend(sys_lines if sys_lines else ["(pusty)"])
            parts.append("=== TELEMETRIA (RAM) ===")
            parts.extend(tele_lines if tele_lines else ["(brak)"])
            body = ("\n".join(parts) + "\n").encode("utf-8")
            self._send_bytes(200, "text/plain; charset=utf-8", body)
            return

        if path == "/api/btforget":
            with self.atom_state.lock:
                self.atom_state.btforget_requests += 1
                self.atom_state.system_log_lines.append("#7 5000 BT forget")
            self._send_json(200, {"ok": True})
            return

        self._serve_static(path)

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length > 0 else b""

        if path == "/api/btforget":
            with self.atom_state.lock:
                self.atom_state.btforget_requests += 1
                self.atom_state.system_log_lines.append("#7 5000 BT forget")
            self._send_json(200, {"ok": True})
            return

        if path == "/api/padmap":
            body_text = raw.decode("utf-8", errors="replace")
            try:
                parsed = json.loads(body_text) if body_text else None
            except json.JSONDecodeError:
                parsed = None
            with self.atom_state.lock:
                mode = self.atom_state.padmap_mode
                self.atom_state.padmap_requests.append({"json": parsed, "mode": mode})
                if mode == "err_500":
                    self._send_json(500, {"ok": False, "error": "save_failed"})
                    return
                if not isinstance(parsed, dict):
                    self._send_json(400, {"ok": False, "error": "json"})
                    return
                pad_id = parsed.get("padId") or self.atom_state.status_payload.get("padId")
                if not isinstance(pad_id, str) or len(pad_id) != 17:
                    self._send_json(400, {"ok": False, "error": "no_pad"})
                    return
                pad_id = pad_id.upper()
                if parsed.get("reset"):
                    next_map = list(DEFAULT_PAD_MAP)
                else:
                    cand = parsed.get("map")
                    if not is_valid_pad_map(cand):
                        self._send_json(400, {"ok": False, "error": "invalid_map"})
                        return
                    next_map = list(cand)
                if next_map == DEFAULT_PAD_MAP:
                    self.atom_state.pad_maps.pop(pad_id, None)
                else:
                    self.atom_state.pad_maps[pad_id] = list(next_map)
                custom = next_map != DEFAULT_PAD_MAP
                saved_count = len(self.atom_state.pad_maps)
                self.atom_state.system_log_lines.append(
                    f"#7 9100 PADMAP {'set' if custom else 'reset'} {pad_id} saved=1"
                )
            self._send_json(
                200,
                {
                    "ok": True,
                    "saved": True,
                    "padId": pad_id,
                    "map": next_map,
                    "custom": custom,
                    "savedCount": saved_count,
                },
            )
            return

        if path != "/api/upload":
            self._send_json(404, {"ok": False, "error": "not_found"})
            return

        body_text = raw.decode("utf-8", errors="replace")
        try:
            parsed_json = json.loads(body_text) if body_text else None
        except json.JSONDecodeError:
            parsed_json = None

        with self.atom_state.lock:
            mode = self.atom_state.upload_mode
            delay_s = self.atom_state.upload_delay_s
            rec = {
                "method": "POST",
                "path": path,
                "body_len": len(raw),
                "body_text": body_text,
                "json": parsed_json,
                "mode": mode,
            }
            self.atom_state.upload_requests.append(rec)

        if delay_s > 0:
            time.sleep(delay_s)

        if mode == "drop":
            self._drop_socket()
            return
        if mode == "err_500":
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append(f"#7 9001 SAVE_ERR rename_failed len={len(raw)}")
            self._send_json(
                500,
                {
                    "ok": False,
                    "runningInRam": True,
                    "saved": False,
                    "error": "rename_failed",
                    "bytes": len(raw),
                    "fsFree": 350000,
                },
            )
            return
        if mode == "err_507":
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append(f"#7 9002 SAVE_ERR no_space len={len(raw)} fs_free=1024")
            self._send_json(
                507,
                {
                    "ok": False,
                    "runningInRam": True,
                    "saved": False,
                    "error": "no_space",
                    "bytes": len(raw),
                    "fsFree": 1024,
                },
            )
            return
        if mode == "err_413":
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append(f"#7 9004 UPLOAD err=too_big len={len(raw)}")
            self._send_json(
                413,
                {
                    "ok": False,
                    "runningInRam": False,
                    "saved": False,
                    "error": "too_big",
                    "bytes": len(raw),
                    "maxBytes": 12000,
                },
            )
            return

        if not raw:
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append("#7 9005 UPLOAD err=empty")
            self._send_json(400, {"ok": False, "runningInRam": False, "saved": False, "error": "empty"})
            return
        if len(raw) > 12000:
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append(f"#7 9006 UPLOAD err=too_big len={len(raw)}")
            self._send_json(
                413,
                {
                    "ok": False,
                    "runningInRam": False,
                    "saved": False,
                    "error": "too_big",
                    "bytes": len(raw),
                    "maxBytes": 12000,
                },
            )
            return
        if not isinstance(parsed_json, dict) or not isinstance(parsed_json.get("loops"), list):
            with self.atom_state.lock:
                self.atom_state.system_log_lines.append(f"#7 9007 UPLOAD err=bad_json len={len(raw)}")
            self._send_json(400, {"ok": False, "runningInRam": False, "saved": False, "error": "json"})
            return

        prog_hash = fnv1a_hex(raw)
        with self.atom_state.lock:
            self.atom_state.program_payload = copy.deepcopy(parsed_json)
            loops_n = len(parsed_json["loops"])
            self.atom_state.system_log_lines.append(f"#7 9010 UPLOAD ok len={len(raw)} loops={loops_n} hash={prog_hash}")
            self.atom_state.system_log_lines.append(f"#7 9011 SAVE_OK len={len(raw)} fs_free=349000")
        self._send_json(
            200,
            {
                "ok": True,
                "runningInRam": True,
                "saved": True,
                "bytes": len(raw),
                "hash": prog_hash,
                "fsFree": 349000,
            },
        )

    def _serve_static(self, raw_path: str) -> None:
        rel = unquote(raw_path.lstrip("/"))
        if not rel or rel.endswith("/"):
            rel = "index.html"
        root = self.web_root.resolve()
        target = (root / rel).resolve()
        try:
            target.relative_to(root)
        except ValueError:
            self._send_bytes(403, "text/plain; charset=utf-8", b"Forbidden")
            return
        if not target.is_file():
            self._send_bytes(404, "text/plain; charset=utf-8", b"Not Found")
            return
        ctype, _ = mimetypes.guess_type(str(target))
        if not ctype:
            ctype = "application/octet-stream"
        if target.suffix == ".woff2":
            ctype = "font/woff2"
        self._send_bytes(200, ctype, target.read_bytes())


class MockAtomServer:
    def __init__(self, web_root: Path, port: int = 0, verbose: bool = False) -> None:
        self.state = MockAtomState()
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", port), MockAtomHandler)
        self.httpd.daemon_threads = True
        self.httpd.atom_state = self.state  # type: ignore[attr-defined]
        self.httpd.web_root = web_root  # type: ignore[attr-defined]
        self.httpd.verbose = verbose  # type: ignore[attr-defined]
        self.thread: threading.Thread | None = None

    @property
    def port(self) -> int:
        return int(self.httpd.server_address[1])

    @property
    def base_url(self) -> str:
        return f"http://127.0.0.1:{self.port}"

    def start(self) -> "MockAtomServer":
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()
        return self

    def stop(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()
        if self.thread and self.thread.is_alive():
            self.thread.join(timeout=2)


def main() -> None:
    parser = argparse.ArgumentParser(description="Lokalny mock HTTP dla Atom Studio")
    parser.add_argument("--port", type=int, default=8765, help="Port serwera (domyślnie 8765)")
    parser.add_argument("--verbose", action="store_true", help="Loguj żądania HTTP")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    srv = MockAtomServer(repo_root / "web_editor", port=args.port, verbose=args.verbose).start()
    print(f"Atom Studio mock działa na {srv.base_url} (Ctrl+C aby zatrzymać)")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        print("\nZamykam serwer...")
        srv.stop()


if __name__ == "__main__":
    main()
