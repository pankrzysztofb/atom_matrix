# M5Atom Matrix + Atomic Motion Base + 8BitDo Lite 2
## Środowisko do programowania serwomechanizmów dla dziecka

Projekt pozwala dziecku na sterowanie platformą robotyczną i serwami za pomocą bezprzewodowego gamepada **8BitDo Lite 2**, a docelowo umożliwia proste, wizualne programowanie zachowań serwomechanizmów.

Disclaimer: This is a personal project. The views, code, and opinions expressed here are my own and do not represent those of my current or past employers.

---

## 1. Dlaczego C++ / Bluepad32 zamiast UIFlow?
- **8BitDo Lite 2** komunikuje się przez klasyczny Bluetooth HID (**Bluetooth Classic BR/EDR**).
- Wbudowany w UIFlow MicroPython na mikrokontrolerze ESP32-PICO-D4 (bez zewnętrznego PSRAM) wspiera jedynie BLE i nie ma pamięci RAM, aby jednocześnie uciągnąć stos BTstack, interpreter Pythona i serwer.
- **Natywne C++ z biblioteką Bluepad32** zapewnia bezpośrednią, bezopóźnieniową obsługę pada 8BitDo Lite 2, pełną stabilność i dostęp do magistrali I2C bazy napędowej.

---

## 2. Krok 1: Proof of Concept (PoC) – Uruchomienie

Ten etap weryfikuje łączność bezprzewodową z padem oraz interakcję z wbudowaną matrycą LED 5x5.

### Wymagania:
- Program **Arduino IDE** (zainstalowany w `/Applications/Arduino IDE.app`)
- Przewód USB-C do podłączenia Atoma do komputera Mac

### Konfiguracja Arduino IDE (jednorazowo):
1. Otwórz **Arduino IDE**.
2. Przejdź do: **Arduino IDE** -> **Settings...** (lub skrót `Cmd + ,`).
3. W polu **Additional boards manager URLs** wklej adres:
   ```text
   https://raw.githubusercontent.com/ricardoquesada/esp32-arduino-lib-builder/master/bluepad32_files/package_esp32_bluepad32_index.json
   ```
   *(jeśli masz już inne adresy, oddziel je przecinkiem)*. Kliknij **OK**.
4. W menu bocznym wejdź w **Boards Manager** (ikona płytki), wpisz `bluepad32` i kliknij **Install** przy pakiecie **ESP32 + Bluepad32**.
5. W menu bocznym wejdź w **Library Manager** (ikona książek), wpisz `FastLED` i zainstaluj bibliotekę **FastLED** (autor: Daniel Garcia).

### Wgranie szkicu:
1. Otwórz plik `atom_matrix.ino` w Arduino IDE.
2. W menu **Tools -> Board** wybierz:
   - **ESP32 + Bluepad32 Arduino** -> **ESP32 Dev Module**
3. W menu **Tools -> Port** wybierz swój port szeregowy Atoma (np. `/dev/cu.usbserial-...` lub `/dev/cu.wchusbserial...`).
4. Kliknij przycisk **Upload** (strzałka w prawo).

### Parowanie pada 8BitDo Lite 2:
1. Ustaw suwak na padzie w pozycji **S** (Switch) lub **D** (Android/D-input).
2. Włącz pad (krótkie naciśnięcie Home/Start).
3. Przytrzymaj mały przycisk parowania na górnej krawędzi pada (obok portu ładowania) przez **3 sekundy**, aż diody na dolnej krawędzi zaczną „biegać”.
4. M5Atom Matrix połączy się z padem automatycznie:
   - Podczas szukania: obracający się błękitny wskaźnik.
   - Po połączeniu: zielona uśmiechnięta buźka!
   - **Lewy drążek (gałka):** punkt na matrycy 5x5 wędruje dokładnie za wychyleniem gałki!
   - **Krzyżak (D-pad):** żółte/pomarańczowe strzałki kierunkowe.
   - **Przyciski A, B, X, Y:** zmiana kolorów i wzory na matrycy.

---

## 3. Całościowy plan projektu

### Etap 1: Proof of Concept (PoC) – Zrealizowany
- Obsługa Bluepad32 na M5Atom Matrix v1.1.
- Reakcja matrycy 5x5 na gałkę analogową, D-pad i przyciski akcji.

### Etap 2: Integracja z Atomic Motion Base (I2C)
- Podłączenie Atoma do bazy Atomic Motion Base (magistrala I2C: piny 25 i 21, adres `0x38`).
- Sterowanie serwami S1-S4 (rejestry `0x00`-`0x03` dla kątów 0-180° lub `0x10`-`0x16` dla mikrosekund impulsu).
- Sterowanie opcjonalnymi silnikami DC M1-M2 (rejestry `0x20`-`0x21`, prędkości -127 do 127).
- Bezpośrednie mapowanie ruchów gałek pada na pozycje serw (np. ramię robota, chwytak, skręt kół).

### Etap 3: Środowisko programowania dla dziecka (Bez kompilacji C++)
Aby dziecko mogło **samodzielnie programować serwa** bez konieczności pisania kodu C++ ani wgrywania programu kablem:
- **Koncepcja A: Web Panel z edytorem klockowym (Blockly):**
  - M5Atom uruchamia lekki punkt dostępowy Wi-Fi (np. sieć `Robot-Atom`).
  - Dziecko na tablecie lub laptopie otwiera stronę w przeglądarce (`192.168.4.1`).
  - W edytorze klocków układa reguły, np.:
    - *Gdy wciśnięty przycisk [A] -> ustaw Serwo 1 na 90 stopni*
    - *Gdy gałka w lewo -> obróć Serwo 2 o 10 stopni*
    - *Gdy wciśnięty przycisk [X] -> wyświetl serduszko na ekranie*
  - Jedno kliknięcie „Wyślij do robota” przesyła prosty plik reguł JSON do pamięci Atoma przez WiFi, a mikrokontroler natychmiast wykonuje program!
- **Koncepcja B: Tryb „Ucz i powtarzaj” (Puppet / Record & Play):**
  - Dziecko steruje serwami padem w czasie rzeczywistym i wciska przycisk nagrywania sekwencji.
  - Następnie może przypisać zapisaną choreografię do konkretnego przycisku na padzie.

---

## 4. Logowanie diagnostyczne i lokalne testy integracyjne IDE

### Diagnostyka (firmware + Web IDE)
- **Firmware (`src/main.cpp`)** rozdziela zdarzenia krytyczne (`BOOT` z numerem uruchomienia i `esp_reset_reason()`, `FS`, `LOAD`, `UPLOAD`, `SAVE_OK`/`SAVE_ERR`, `WIFI`, `PAD on/off`, `BT forget`) zapisywane atomowo do `/session.log` od wysokoczęstotliwościowej telemetrii (`SERVO`, `BTN`) trzymanej wyłącznie w RAM. Dzięki temu ruch gałką pada nie nadpisuje historii błędów i wgrywań.
- **Dziennik robota** dostępny jest na żywo pod `GET /api/log`.
- **Web IDE (`web_editor/index.html`)** rejestruje zdarzenia po stronie przeglądarki w pierścieniu `window.__atomLog` (zmiany na płótnie, wygenerowany JSON, próby HTTP, błędy i zmiany statusu połączenia). Przycisk **Logi** na górnym pasku otwiera modal diagnostyczny łączący logi przeglądarki z `GET /api/log` oraz eksportem do pliku `.log`.

### Lokalne testy integracyjne IDE (bez podłączonego Atoma)
Katalog `tests/` (poza `web_editor/` / `data/`, aby nie powiększać obrazu LittleFS) zawiera lokalny mock HTTP Atoma oraz zestaw testów w prawdziwej przeglądarce headless (Chromium / Playwright).

Uruchomienie całej paczki testów jedną komendą:
```bash
./tests/run_tests.sh
```
*(Wymagany Python z pakietem `playwright` i zainstalowaną przeglądarką Chromium; skrypt automatycznie wykrywa odpowiedni interpreter, np. `python3.11`.)*

Aby uruchomić edytor lokalnie w przeglądarce z mockiem Atoma bez fizycznego sprzętu:
```bash
python3.11 tests/mock_atom_server.py --port 8765
```
Następnie otwórz `http://127.0.0.1:8765/`.

---

## TODO

- **Aktualizacja Bluepad32 po wyjściu v5.0 z bety:** Projekt korzysta obecnie z komponentów **Bluepad32 `5.0.0-beta1`** + BTstack `1.8.3` (`components/bluepad32`, `components/bluepad32_arduino`, `external/btstack`) pod `pioarduino 61.04.00` (ESP-IDF 6.1 + Arduino 4.0), żeby obsłużyć pady **Nintendo Switch 2 (Pro Controller 2 i Joy-Con 2)** po BLE obok 8BitDo Lite 2 po BT Classic.
  - Sprawdzić po wydaniu stabilnego **Bluepad32 5.0.0** (oraz ewentualnego odświeżenia `pio-framework-bluepad32` / `esp-idf-arduino-bluepad32-template`), czy można zaktualizować bibliotekę.
  - Przy aktualizacji zweryfikować, czy w upstreamie weszły już nasze lokalne poprawki:
    1. odczyt baterii Switch 2 z napięcia w mV (`report[31..32]`) zamiast `report[3]` w `uni_hid_parser_switch2.c`,
    2. nazwy modeli Switch 2 (`CONTROLLER_TYPE_Switch2*`) i pole `name` (nazwa BT urządzenia) w `components/bluepad32_arduino`.

---

## Licencja

Firmware, edytor i dokumentacja tego repozytorium są na licencji MIT. Autor: Krzysztof Bury. Tekst: [LICENSE](LICENSE).

Pliki osób trzecich zostają na swoich licencjach:

- **Blockly 13.3.0** (`web_editor/js/blockly.min.js`, `web_editor/js/pl.js`) — Apache License 2.0, Copyright 2011 Google LLC. Ten zapis dotyczy wyłącznie biblioteki Blockly. Tekst: [third_party/blockly/LICENSE](third_party/blockly/LICENSE).
- **Plus Jakarta Sans** (`web_editor/fonts/`) — SIL Open Font License 1.1, Copyright 2020 The Plus Jakarta Sans Project Authors. Tekst: [web_editor/fonts/OFL.txt](web_editor/fonts/OFL.txt).
- **Bluepad32 5.0.0-beta1** (`components/bluepad32`, `components/bluepad32_arduino`) — Apache License 2.0, Copyright Ricardo Quesada and contributors.
- **BTstack v1.8.3** (`external/btstack`, submoduł git) — BSD 3-Clause License, Copyright BlueKitchen GmbH.
