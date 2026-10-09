#include <Arduino.h>
#include <Bluepad32.h>
#include <Adafruit_NeoPixel.h>

/* =========================================================================
 * PROOF OF CONCEPT (PoC): M5Atom Matrix v1.1 + 8BitDo Lite 2 (Bluetooth Classic)
 * =========================================================================
 * Sterownik LED: Adafruit_NeoPixel (sprzętowy RMT driver na ESP32)
 * Zapobiega przegrzewaniu i zapewnia stabilne czasy sygnału WS2812C na GPIO 27.
 * =========================================================================
 */

// Konfiguracja sprzętowa M5Atom Matrix
#define MATRIX_LED_PIN   27      // Wbudowana matryca RGB LED (WS2812C)
#define NUM_LEDS         25      // Siatka 5x5 pikseli
#define LED_BRIGHTNESS   20      // Bezpieczna jasność (nie oślepia i nie grzeje)
#define BUTTON_PIN       39      // Wbudowany przycisk główny na obudowie Atoma

Adafruit_NeoPixel matrix(NUM_LEDS, MATRIX_LED_PIN, NEO_GRB + NEO_KHZ800);
ControllerPtr myController = nullptr;

// Pomocnicza funkcja indeksowania pikseli (x: 0..4, y: 0..4)
inline int getPixelIndex(int x, int y) {
    if (x < 0) x = 0;
    if (x > 4) x = 4;
    if (y < 0) y = 0;
    if (y > 4) y = 4;
    return (y * 5) + x;
}

// Ustawienie pojedynczego piksela
void setPixel(int x, int y, uint32_t color) {
    matrix.setPixelColor(getPixelIndex(x, y), color);
}

// Wypełnienie całej matrycy jednym kolorem
void fillMatrix(uint32_t color) {
    for (int i = 0; i < NUM_LEDS; i++) {
        matrix.setPixelColor(i, color);
    }
}

// Rysowanie predefiniowanego wzoru 5x5 z tablicy 25 wartości
void drawBitmap(const uint8_t pattern[25], uint32_t color) {
    matrix.clear();
    for (int i = 0; i < NUM_LEDS; i++) {
        if (pattern[i]) {
            matrix.setPixelColor(i, color);
        }
    }
}

// --- Wzory ikon ---
const uint8_t SMILE_ICON[25] = {
    0, 0, 0, 0, 0,
    0, 1, 0, 1, 0,
    0, 0, 0, 0, 0,
    1, 0, 0, 0, 1,
    0, 1, 1, 1, 0
};

const uint8_t ARROW_UP[25] = {
    0, 0, 1, 0, 0,
    0, 1, 1, 1, 0,
    1, 0, 1, 0, 1,
    0, 0, 1, 0, 0,
    0, 0, 1, 0, 0
};

const uint8_t ARROW_DOWN[25] = {
    0, 0, 1, 0, 0,
    0, 0, 1, 0, 0,
    1, 0, 1, 0, 1,
    0, 1, 1, 1, 0,
    0, 0, 1, 0, 0
};

const uint8_t ARROW_LEFT[25] = {
    0, 0, 1, 0, 0,
    0, 1, 0, 0, 0,
    1, 1, 1, 1, 1,
    0, 1, 0, 0, 0,
    0, 0, 1, 0, 0
};

const uint8_t ARROW_RIGHT[25] = {
    0, 0, 1, 0, 0,
    0, 0, 0, 1, 0,
    1, 1, 1, 1, 1,
    0, 0, 0, 1, 0,
    0, 0, 1, 0, 0
};

const uint8_t LETTER_X[25] = {
    1, 0, 0, 0, 1,
    0, 1, 0, 1, 0,
    0, 0, 1, 0, 0,
    0, 1, 0, 1, 0,
    1, 0, 0, 0, 1
};

// --- Callbacks dla Bluepad32 ---

void onConnectedController(ControllerPtr ctl) {
    if (myController == nullptr) {
        ControllerProperties properties = ctl->getProperties();
        Serial.printf(">>> [BT] Podlaczono kontroler! Model: %s (VID: 0x%04x, PID: 0x%04x)\n",
                      ctl->getModelName().c_str(),
                      properties.vendor_id,
                      properties.product_id);
        myController = ctl;
        
        // Animacja powitalna po podłączeniu
        drawBitmap(SMILE_ICON, matrix.Color(0, 255, 0));
        matrix.show();
        delay(800);
    }
}

void onDisconnectedController(ControllerPtr ctl) {
    if (myController == ctl) {
        Serial.println(">>> [BT] Kontroler zostal odlaczony.");
        myController = nullptr;
    }
}

// Animacja wyszukiwania (gdy brak połączonego pada)
void showSearchingAnimation() {
    static uint8_t step = 0;
    static unsigned long lastAnimTime = 0;

    if (millis() - lastAnimTime < 120) return;
    lastAnimTime = millis();

    matrix.clear();
    // Obracający się niebieski punkt w środkowej ramce
    const int path[8][2] = {
        {1, 1}, {2, 1}, {3, 1},
        {3, 2}, {3, 3},
        {2, 3}, {1, 3}, {1, 2}
    };

    int x = path[step % 8][0];
    int y = path[step % 8][1];
    setPixel(x, y, matrix.Color(0, 150, 255));      // Jasnoniebieski ruchomy punkt
    setPixel(2, 2, matrix.Color(0, 10, 50));        // Delikatny środek
    matrix.show();

    step++;
}

// Przetwarzanie wejść z kontrolera
void handleControllerInput(ControllerPtr ctl) {
    matrix.clear();

    // 1. Sprawdzenie D-pada (krzyżak)
    uint8_t dpad = ctl->dpad();
    if (dpad & DPAD_UP) {
        drawBitmap(ARROW_UP, matrix.Color(255, 220, 0));
        matrix.show();
        return;
    }
    if (dpad & DPAD_DOWN) {
        drawBitmap(ARROW_DOWN, matrix.Color(255, 220, 0));
        matrix.show();
        return;
    }
    if (dpad & DPAD_LEFT) {
        drawBitmap(ARROW_LEFT, matrix.Color(255, 120, 0));
        matrix.show();
        return;
    }
    if (dpad & DPAD_RIGHT) {
        drawBitmap(ARROW_RIGHT, matrix.Color(255, 120, 0));
        matrix.show();
        return;
    }

    // 2. Sprawdzenie przycisków A, B, X, Y
    if (ctl->a()) { // Przycisk A
        fillMatrix(matrix.Color(255, 0, 0));
        matrix.show();
        return;
    }
    if (ctl->b()) { // Przycisk B
        fillMatrix(matrix.Color(0, 255, 0));
        matrix.show();
        return;
    }
    if (ctl->x()) { // Przycisk X
        drawBitmap(LETTER_X, matrix.Color(0, 255, 255));
        matrix.show();
        return;
    }
    if (ctl->y()) { // Przycisk Y
        fillMatrix(matrix.Color(255, 0, 255));
        matrix.show();
        return;
    }

    // 3. Sprawdzenie drążka analogowego (Left Stick)
    int rawX = ctl->axisX();
    int rawY = ctl->axisY();

    const int deadzone = 80;
    bool stickMoved = (abs(rawX) > deadzone || abs(rawY) > deadzone);

    int posX = map(constrain(rawX, -512, 511), -512, 511, 0, 4);
    int posY = map(constrain(rawY, -512, 511), -512, 511, 0, 4);

    if (stickMoved) {
        // Pozycja gałki - biały punkt
        setPixel(posX, posY, matrix.Color(255, 255, 255));

        // Subtelna poświata przy mocniejszym wychyleniu
        if (abs(rawX) > 350 || abs(rawY) > 350) {
            if (posX > 0) setPixel(posX - 1, posY, matrix.Color(0, 40, 0));
            if (posX < 4) setPixel(posX + 1, posY, matrix.Color(0, 40, 0));
            if (posY > 0) setPixel(posX, posY - 1, matrix.Color(0, 40, 0));
            if (posY < 4) setPixel(posX, posY + 1, matrix.Color(0, 40, 0));
        }
    } else {
        // Stan czuwania (połączony, brak akcji) - zielona kontrolka online
        setPixel(0, 0, matrix.Color(0, 50, 0));
        setPixel(2, 2, matrix.Color(10, 10, 40));
    }

    matrix.show();
}

void setup() {
    Serial.begin(115200);
    delay(400);
    Serial.println("\n==========================================");
    Serial.println("  M5Atom Matrix + 8BitDo Lite 2 PoC Start ");
    Serial.println("==========================================");

    // Konfiguracja przycisku głównego Atoma
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    // Inicjalizacja matrycy NeoPixel
    matrix.begin();
    matrix.setBrightness(LED_BRIGHTNESS);
    matrix.clear();
    matrix.show();

    // Inicjalizacja Bluepad32
    Serial.printf("Wersja firmware Bluepad32: %s\n", BP32.firmwareVersion());
    BP32.setup(&onConnectedController, &onDisconnectedController);

    Serial.println("Oczekiwanie na sparowanie pada 8BitDo Lite 2...");
    Serial.println("Wskazowka: Przelacz pad w tryb 'S' lub 'D' i przytrzymaj maly przycisk parowania na 3 sek.");
}

void loop() {
    // 1. Aktualizacja stanu Bluepad32
    bool dataUpdated = BP32.update();

    // 2. Obsługa przycisku fizycznego na Atomie (reset parowania)
    if (digitalRead(BUTTON_PIN) == LOW) {
        delay(50);
        if (digitalRead(BUTTON_PIN) == LOW) {
            Serial.println(">>> [BTN] Wcisnieto glowny przycisk Atoma - czyszczenie kluczy BT...");
            fillMatrix(matrix.Color(150, 0, 200));
            matrix.show();
            BP32.forgetBluetoothKeys();
            delay(1000);
        }
    }

    // 3. Wizualizacja i reakcja
    if (myController && myController->isConnected()) {
        if (dataUpdated && myController->hasData()) {
            handleControllerInput(myController);
        }
    } else {
        showSearchingAnimation();
    }

    delay(10);
}
