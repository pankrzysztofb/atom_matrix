#!/usr/bin/env python3
"""Zbiera surowe wartości obu gałek z Atoma, sprzed martwej strefy.

Atom po komendzie „logaxes” wypisuje co 20 ms (tyle samo, co pętla robota):

    AX <pad 0|1> <LX> <LY> <RX> <RY>

Zakres osi to około −512…511. Skrypt niczego nie obcina.

Najpierw wgraj ten firmware, zamknij monitor szeregowy i puść obie gałki:

    pio run -t upload
    python3 tools/stick_log.py

Port bierze z upload_port w platformio.ini, jeśli ten plik urządzenia istnieje.
"""

import argparse
import glob
import os
import sys
import time

AXES = ("LX", "LY", "RX", "RY")
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def port_from_ini(root=ROOT):
    path = os.path.join(root, "platformio.ini")
    try:
        text = open(path, encoding="utf-8").read()
    except OSError:
        return ""
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("upload_port"):
            _, _, value = stripped.partition("=")
            return value.strip().strip('"').strip("'")
    return ""


def detect_port(explicit):
    if explicit:
        return explicit
    preferred = port_from_ini()
    found = []
    for pattern in (
        "/dev/cu.usbserial*",
        "/dev/cu.wchusbserial*",
        "/dev/cu.usbmodem*",
        "/dev/cu.SLAB_USBtoUART*",
        "/dev/ttyUSB*",
        "/dev/ttyACM*",
    ):
        found.extend(sorted(glob.glob(pattern)))
    if preferred and (not found or preferred in found or os.path.exists(preferred)):
        return preferred
    if len(found) == 1:
        return found[0]
    if not found:
        raise SystemExit("Nie widzę portu USB Atoma. Podaj go: --port /dev/cu.usbserial-...")
    raise SystemExit("Jest kilka portów, wybierz jeden przez --port:\n" + "\n".join(found))


def parse_stream(lines):
    state = {"began": False, "ended": False, "model": "", "samples": []}
    for raw in lines:
        line = raw.strip()
        if line.startswith("AXBEGIN"):
            state["began"] = True
        elif line.startswith("AXMODEL"):
            parts = line.split(None, 1)
            state["model"] = parts[1] if len(parts) > 1 else ""
        elif line == "AXEND":
            state["ended"] = True
        elif line.startswith("AX "):
            parts = line.split()
            if len(parts) != 6:
                continue
            try:
                on, lx, ly, rx, ry = (int(part) for part in parts[1:])
            except ValueError:
                continue
            state["samples"].append((on, lx, ly, rx, ry))
    return state


def _axis_column(samples, index):
    return [sample[index] for sample in samples]


def summarize(state):
    samples = state["samples"]
    connected = [sample for sample in samples if sample[0] == 1]
    lines = []
    model = state["model"] or "-"
    lines.append(f"model={model}")
    lines.append(f"linii={len(samples)} z_padem={len(connected)} bez_pada={len(samples) - len(connected)}")
    if not connected:
        lines.append("brak próbek z podłączonym padem")
        return "\n".join(lines), None

    peak = 0
    moved = False
    for offset, name in enumerate(AXES, start=1):
        values = _axis_column(connected, offset)
        unique = sorted(set(values))
        abs_peak = max(abs(value) for value in values)
        peak = max(peak, abs_peak)
        mean = sum(values) / len(values)
        if abs_peak > 40:
            moved = True
        shown = " ".join(str(value) for value in unique[:24])
        if len(unique) > 24:
            shown += " …"
        lines.append(
            f"{name} min={min(values)} max={max(values)} "
            f"srednia={mean:.2f} max_abs={abs_peak} rozne={len(unique)} [{shown}]"
        )
    # Firmware zeruje abs(raw) < STICK_DEADZONE, więc próg musi być o 1 większy od największej próbki.
    lines.append(f"najwieksze_odchylenie={peak}")
    lines.append(f"prog_ktory_zeruje_te_probki={peak + 1}")
    lines.append("obecny_prog=48")
    if moved:
        lines.append("uwaga=któraś oś wyszła poza 40. Puść obie gałki i powtórz, ta seria nie mierzy drżenia.")
    elif peak == 0:
        lines.append("uwaga=przez cały pomiar wszystkie osie były dokładnie 0")
    return "\n".join(lines), peak


def write_csv(path, samples):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("i,pad,lx,ly,rx,ry\n")
        for index, sample in enumerate(samples):
            handle.write(f"{index},{sample[0]},{sample[1]},{sample[2]},{sample[3]},{sample[4]}\n")


def capture(port, seconds):
    try:
        import serial
    except ImportError:
        raise SystemExit("Brak pyserial. Zainstaluj: python3 -m pip install pyserial")

    print(f"Port {port}, {seconds} s, co 20 ms.", file=sys.stderr)
    print("Puść obie gałki i nic ich nie ruszaj. Program na Atomie dalej działa.", file=sys.stderr)
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    try:
        ser.open()
    except serial.SerialException as exc:
        raise SystemExit(f"Nie otwieram {port}: {exc}\nZamknij monitor szeregowy, jeśli jest włączony.")

    buffer = ""
    boot = False
    deadline = time.time() + 2.0
    while time.time() < deadline:
        chunk = ser.read(256)
        if not chunk:
            continue
        buffer += chunk.decode("utf-8", errors="replace")
        if "Atom Studio start" in buffer:
            boot = True
            break

    if boot:
        print("USB zresetowało Atoma. Czekam, aż pad wróci (do 30 s).", file=sys.stderr)
        deadline = time.time() + 30.0
        seen_pad = False
        while time.time() < deadline:
            chunk = ser.read(256)
            if not chunk:
                continue
            buffer += chunk.decode("utf-8", errors="replace")
            if "pad=1" in buffer or "Pad polaczony" in buffer:
                seen_pad = True
                break
        if not seen_pad:
            ser.close()
            raise SystemExit("Pad nie wrócił po restarcie Atoma. Włącz pada (tryb S albo D) i uruchom skrypt jeszcze raz.")
        buffer = ""

    for left in range(3, 0, -1):
        print(f"Start za {left} s — gałki puszczone.", file=sys.stderr)
        time.sleep(1)
        waiting = ser.in_waiting
        if waiting:
            ser.read(waiting)

    ser.write(f"logaxes {seconds}\n".encode("ascii"))
    ser.flush()

    collected = []
    began = False
    begin_deadline = time.time() + 8
    end_deadline = time.time() + seconds + 12
    while time.time() < (end_deadline if began else begin_deadline):
        chunk = ser.read(512)
        if not chunk:
            continue
        buffer += chunk.decode("utf-8", errors="replace")
        while "\n" in buffer:
            line, buffer = buffer.split("\n", 1)
            collected.append(line)
            if line.strip().startswith("AXBEGIN"):
                began = True
            if line.strip() == "AXEND":
                ser.close()
                return collected
    ser.close()
    if not began:
        raise SystemExit(
            "Atom nie odesłał AXBEGIN. Wgraj ten firmware komendą pio run -t upload i uruchom skrypt jeszcze raz."
        )
    print("Nie było AXEND, podsumowuję to, co doszło.", file=sys.stderr)
    return collected


def self_test():
    rest = ["AXBEGIN 20", "AXMODEL 8BitDo Lite 2"]
    for i in range(10):
        lx = (0, 4, -4, 0)[i % 4]
        ly = (0, -4, 4, 0)[i % 4]
        rx = (1, 0, -1, 0)[i % 4]
        ry = 0
        rest.append(f"AX 1 {lx} {ly} {rx} {ry}")
    rest.append("AX 0 0 0 0 0")
    rest.append("AXEND")
    state = parse_stream(rest)
    text, peak = summarize(state)
    assert state["began"] and state["ended"], text
    assert state["model"] == "8BitDo Lite 2", state["model"]
    assert len(state["samples"]) == 11, len(state["samples"])
    assert peak == 4, peak
    assert "prog_ktory_zeruje_te_probki=5" in text, text
    assert "z_padem=10" in text, text
    assert "RX min=-1 max=1" in text, text

    moved = ["AX 1 0 200 0 0", "AXEND"]
    text, peak = summarize(parse_stream(moved))
    assert peak == 200 and "poza 40" in text, text

    empty = parse_stream(["AX 0 9 9 9 9", "AXEND"])
    text, peak = summarize(empty)
    assert peak is None and "brak próbek" in text, text

    ini_port = port_from_ini()
    assert ini_port.startswith("/dev/"), ini_port
    print("self-test ok")
    print(summarize(state)[0])


def main():
    parser = argparse.ArgumentParser(description="Surowe logi obu gałek z Atoma, sprzed martwej strefy.")
    parser.add_argument("--port", help="Port szeregowy Atoma. Domyślnie upload_port z platformio.ini.")
    parser.add_argument("--seconds", type=int, default=20, help="Czas pomiaru przy puszczonych gałkach (5–60).")
    parser.add_argument("--self-test", action="store_true", help="Sprawdza liczenie progu na sztucznych próbkach.")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    seconds = min(60, max(5, args.seconds))
    lines = capture(detect_port(args.port), seconds)
    state = parse_stream(lines)
    text, _peak = summarize(state)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    csv_path = os.path.join(os.getcwd(), f"stick-log-{stamp}.csv")
    write_csv(csv_path, state["samples"])
    print(text)
    print(f"csv={csv_path}")
    if not any(sample[0] == 1 for sample in state["samples"]):
        raise SystemExit(2)


if __name__ == "__main__":
    main()
