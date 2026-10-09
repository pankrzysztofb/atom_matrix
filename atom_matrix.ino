#include <Arduino.h>
#include <Bluepad32.h>
#include <FastLED.h>

/* =========================================================================
 * PROOF OF CONCEPT (PoC): M5Atom Matrix v1.1 + 8BitDo Lite 2 (Bluetooth Classic)
 * =========================================================================
 * Cel:
 * 1. Nawiązanie połączenia bezprzewodowego z padem 8BitDo Lite 2 za pomocą Bluepad32.
 * 2. Prezentacja stanu połączenia na matrycy LED 5x5:
 *    - Szukanie kontrolera: pulsujący/obracający się niebieski wskaźnik.
 *    - Połączenie nawiązane: zielona uśmiechnięta buźka.
 * 3. Wizualna reakcja na sterowanie padem w czasie rzeczywistym:
 *    - Lewy drążek (analog stick): płynne przesuwanie świecącego punktu na matrycy 5x5.
 *    - D-Pad (krzyżak): animowane strzałki kierunkowe (Góra, Dół, Lewo, Prawo).
 *    - Przyciski A, B, X, Y: zmiana kolorów i unikalne symbole.
 * =========================================================================
 */

// Konfiguracja sprzętowa M5Atom Matrix
#define MATRIX_LED_PIN   27      // Wbudowana matryca RGB LED (WS2812C)
#define NUM_LEDS         25      // Siatka 5x5 pikseli
#define LED_BRIGHTNESS   25      // Bezpieczna jasność (chroni oczy i zapobiega nagrzewaniu)
#define BUTTON_PIN       39      // Wbudowany przycisk główny na obudowie Atoma

CRGB leds[NUM_LEDS];
ControllerPtr myController = nullptr;

// Pomocnicza funkcja indeksowania pikseli (x: 0..4, y: 0..4)
inline int getPixelIndex(int x, int y) {
    if (x < 0) x = 0;
    if (x > 4) x = 4;
    if (y < 0) y = 0;
    if (y > 4) y = 4;
    return (y * 5) + x;
}

// Czyszczenie całej matrycy
void clearMatrix() {
    fill_solid(leds, NUM_LEDS, CRGB::Black);
}

// Ustawienie pojedynczego piksela
void setPixel(int x, int y, CRGB color) {
    leds[getPixelIndex(x, y)] = color;
}

// Rysowanie predefiniowanego wzoru 5x5 z tablicy 25 wartości
void drawBitmap(const uint8_t pattern[25], CRGB color) {
    clearMatrix();
    for (int i = 0; i < NUM_LEDS; i++) {
        if (pattern[i]) {
            leds[i] = color;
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
        drawBitmap(SMILE_ICON, CRGB::Green);
        FastLED.show();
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

    if (millis() - lastAnimTime < 150) return;
    lastAnimTime = millis();

    clearMatrix();
    // Obracający się niebieski punkt w środkowej ramce
    const int path[8][2] = {
        {1, 1}, {2, 1}, {3, 1},
        {3, 2}, {3, 3},
        {2, 3}, {1, 3}, {1, 2}
    };

    int x = path[step % 8][0];
    int y = path[step % 8][1];
    setPixel(x, y, CRGB::DeepSkyBlue);
    setPixel(2, 2, CRGB::Navy); // Delikatny środek
    FastLED.show();

    step++;
}

// Przetwarzanie wejść z kontrolera
void handleControllerInput(ControllerPtr ctl) {
    clearMatrix();

    // 1. Sprawdzenie D-pada (krzyżak)
    uint8_t dpad = ctl->dpad();
    if (dpad & DPAD_UP) {
        drawBitmap(ARROW_UP, CRGB::Yellow);
        FastLED.show();
        return;
    }
    if (dpad & DPAD_DOWN) {
        drawBitmap(ARROW_DOWN, CRGB::Yellow);
        FastLED.show();
        return;
    }
    if (dpad & DPAD_LEFT) {
        drawBitmap(ARROW_LEFT, CRGB::Orange);
        FastLED.show();
        return;
    }
    if (dpad & DPAD_RIGHT) {
        drawBitmap(ARROW_RIGHT, CRGB::Orange);
        FastLED.show();
        return;
    }

    // 2. Sprawdzenie przycisków A, B, X, Y
    if (ctl->a()) { // Zwykle prawy / dolny (zależnie od profilu)
        fill_solid(leds, NUM_LEDS, CRGB::Red);
        FastLED.show();
        return;
    }
    if (ctl->b()) {
        fill_solid(leds, NUM_LEDS, CRGB::Green);
        FastLED.show();
        return;
    }
    if (ctl->x()) {
        drawBitmap(LETTER_X, CRGB::Cyan);
        FastLED.show();
        return;
    }
    if (ctl->y()) {
        fill_solid(leds, NUM_LEDS, CRGB::Magenta);
        FastLED.show();
        return;
    }

    // 3. Sprawdzenie drążka analogowego (Left Stick)
    // Zakres osi w Bluepad32: około -511 do +512
    int rawX = ctl->axisX();
    int rawY = ctl->axisY();

    // Strefa martwa (deadzone), żeby kursor nie drżał w pozycji spoczynkowej
    const int deadzone = 80;
    bool stickMoved = (abs(rawX) > deadzone || abs(rawY) > deadzone);

    // Mapowanie wartości gałki (-511..512) na siatkę ekranu (0..4)
    // Lewo (-511) -> x=0, Prawo (+511) -> x=4
    // Góra (-511) -> y=0, Dół (+511) -> y=4
    int posX = map(constrain(rawX, -512, 511), -512, 511, 0, 4);
    int posY = map(constrain(rawY, -512, 511), -512, 511, 0, 4);

    if (stickMoved) {
        // Pozycja gałki - świecąca biało-zielona kropka
        setPixel(posX, posY, CRGB::White);

        // Subtelna poświata sąsiednich pikseli przy maksymalnym wychyleniu
        if (abs(rawX) > 400 || abs(rawY) > 400) {
            if (posX > 0) setPixel(posX - 1, posY, CRGB(0, 30, 0));
            if (posX < 4) setPixel(posX + 1, posY, CRGB(0, 30, 0));
            if (posY > 0) setPixel(posX, posY - 1, CRGB(0, 30, 0));
            if (posY < 4) setPixel(posX, posY + 1, CRGB(0, 30, 0));
        }
    } else {
        // Stan czuwania (kontroler połączony, nic nie wciśnięte)
        // Mała zielona kropka w rogu informująca o aktywnym połączeniu
        setPixel(0, 0, CRGB(0, 40, 0));
        setPixel(2, 2, CRGB(10, 10, 30)); // Delikatny punkt centralny
    }

    FastLED.show();
}

void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println("\n==========================================");
    Serial.println("  M5Atom Matrix + 8BitDo Lite 2 PoC Start ");
    Serial.println("==========================================");

    // Konfiguracja przycisku głównego Atoma
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    // Inicjalizacja matrycy WS2812
    FastLED.addLeds<WS2812, MATRIX_LED_PIN, GRB>(leds, NUM_LEDS);
    FastLED.setBrightness(LED_BRIGHTNESS);
    clearMatrix();
    FastLED.show();

    // Inicjalizacja Bluepad32
    Serial.printf("Wersja firmware Bluepad32: %s\n", BP32.firmwareVersion());
    BP32.setup(&onConnectedController, &onDisconnectedController);

    Serial.println("Oczekiwanie na sparowanie pada 8BitDo Lite 2...");
    Serial.println("Wskazowka: Przelacz pad w tryb 'S' lub 'D' i przytrzymaj maly przycisk parowania na 3 sek.");
}

void loop() {
    // 1. Aktualizacja stanu Bluepad32 (musi być wywoływana w każdej pętli)
    bool dataUpdated = BP32.update();

    // 2. Obsługa przycisku fizycznego na Atomie (opcja: wyczyszczenie parowania po przytrzymaniu)
    if (digitalRead(BUTTON_PIN) == LOW) {
        delay(50);
        if (digitalRead(BUTTON_PIN) == LOW) {
            Serial.println(">>> [BTN] Wcisnieto glowny przycisk Atoma - czyszczenie kluczy BT...");
            fill_solid(leds, NUM_LEDS, CRGB::Purple);
            FastLED.show();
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

    delay(10); // Krótkie opóźnienie dla stabilności pętli
}
