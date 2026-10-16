#include <Arduino.h>
#include <ArduinoJson.h>
#include <Bluepad32.h>
#include <Adafruit_NeoPixel.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include "esp_coexist.h"
#include <freertos/semphr.h>

#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#define WIFI_PASS ""
#endif

/* Atom Studio — M5Atom Matrix v1.1 na Atomic Motion v1.2.
 * Program z edytora przychodzi jako JSON (POST /api/upload).
 * Kilka pętli WHILE wykonuje się na zmianę, raz na klatkę, także bez pada.
 * Silnik bez komendy w tej klatce staje. Serwo trzyma ostatni kąt.
 */

static const int MATRIX_PIN = 27;
static const int NUM_LEDS = 25;
static const int BUTTON_PIN = 39;
static const uint8_t MOTION_ADDR = 0x38;
static const uint8_t INA_ADDR = 0x40;
static const int STICK_DEADZONE = 48;

static const char *AP_SSID = "Atom-Studio";

// Ten sam program, co startowy w edytorze: gałka L↕ kręci M1, A zamienia buźkę na serce.
static const char DEMO_JSON[] = R"json({
  "loops": [
    {
      "while": {"type": "bool", "value": true},
      "actions": [
        {
          "type": "motor",
          "channel": 1,
          "speed": {
            "type": "map",
            "value": {"type": "axis", "axis": "L↕"},
            "in": [-512, 511],
            "out": [80, -80]
          }
        }
      ]
    },
    {
      "while": {"type": "bool", "value": true},
      "actions": [
        {
          "type": "if_else",
          "condition": {"type": "btn_pressed", "btn": "A"},
          "then": [{"type": "matrix", "icon": "HEART", "color": "RED"}],
          "else": [{"type": "matrix", "icon": "CIRCLE", "color": "GREEN"}]
        }
      ]
    }
  ]
})json";

Adafruit_NeoPixel matrix(NUM_LEDS, MATRIX_PIN, NEO_GRB + NEO_KHZ800);
ControllerPtr myController = nullptr;
WebServer server(80);
Preferences prefs;
JsonDocument program;

bool editorOk = false;
bool motionOk = false;
bool inaOk = false;
bool atomPressed = false;
float batteryVolts = -1;
unsigned long matrixHoldUntil = 0;

struct VarSlot {
    char name[24];
    float value;
    bool used;
};
VarSlot vars[24];

struct IconDef {
    const char *name;
    uint8_t pixels[25];
};

static const IconDef ICONS[] = {
    {"EMPTY", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"DOT", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"HEART", {0, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0}},
    {"CIRCLE", {0, 1, 1, 1, 0, 1, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 1, 0, 1, 1, 1, 0}},
    {"SQUARE", {1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1}},
    {"TRIANGLE", {0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}},
    {"SMILE", {0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 1, 0}},
    {"ROBOT_EYES", {0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0}},
    {"SAD", {0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 0, 0, 0, 1}},
    {"ANGRY", {1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0}},
    {"ARROW_UP", {0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0}},
    {"ARROW_DOWN", {0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0}},
    {"ARROW_LEFT", {0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0}},
    {"ARROW_RIGHT", {0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0}},
    {"BOLT", {0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0}},
    {"BATTERY", {0, 1, 1, 1, 0, 1, 0, 0, 0, 1, 1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1}},
    {"CHECK", {0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"CROSS", {1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 1}},
};

int frameMotor[2];
bool frameMotorSet[2];
int lastMotorLog[2] = {0, 0};
int sentServo[4] = {-999, -999, -999, -999};
int loggedServo[4] = {-999, -999, -999, -999};
unsigned long lastServoWriteAt[4] = {0, 0, 0, 0};

// Ostatnie zdarzenia sesji. Po resecie (wtyczka USB) lecą na Serial,
// a na żywo są pod http://atom.local/api/log
static const int LOG_LINES = 120;
static const int LOG_LEN = 80;
static char logRing[LOG_LINES][LOG_LEN];
static int logNext = 0;
static int logFilled = 0;
static bool logDirty = false;

static const char *BTN_NAMES[] = {
    "A", "B", "X", "Y", "L1", "R1", "L2", "R2", "UP", "DOWN", "LEFT", "RIGHT"
};
static const int BTN_COUNT = 12;
static const unsigned long BTN_DEBOUNCE_MS = 30;

SemaphoreHandle_t padLock = nullptr;
volatile bool forgetBtRequested = false;
volatile bool stopMotorsRequested = false;
volatile bool padSawData = false;
unsigned long padConnectedAt = 0;

struct BtNote {
    char text[56];
};
static BtNote btNotes[8];
static int btNoteW = 0;
static int btNoteR = 0;

struct PadSnap {
    bool connected;
    int battery;
    int axis[4];
    bool rawBtn[12];
    char model[24];
};
PadSnap padSnap;

bool btnStable[BTN_COUNT];
bool btnLastRaw[BTN_COUNT];
unsigned long btnChangeAt[BTN_COUNT];
uint16_t btnGlitchN[BTN_COUNT];
unsigned long btnGlitchLogAt[BTN_COUNT];

void note(const char *msg);
void saveLog();

void note(const char *msg) {
    snprintf(logRing[logNext], LOG_LEN, "%lu %s", millis(), msg);
    Serial.println(logRing[logNext]);
    logNext = (logNext + 1) % LOG_LINES;
    if (logFilled < LOG_LINES) logFilled++;
    logDirty = true;
}

void saveLog() {
    if (!logDirty || !editorOk) return;
    File file = LittleFS.open("/session.log", "w");
    if (!file) return;
    int start = (logFilled == LOG_LINES) ? logNext : 0;
    for (int i = 0; i < logFilled; i++) file.println(logRing[(start + i) % LOG_LINES]);
    file.close();
    logDirty = false;
}

void loadLog() {
    if (!editorOk) return;
    File file = LittleFS.open("/session.log", "r");
    if (!file) return;
    while (file.available()) {
        String line = file.readStringUntil('\n');
        line.trim();
        if (!line.length()) continue;
        strncpy(logRing[logNext], line.c_str(), LOG_LEN - 1);
        logRing[logNext][LOG_LEN - 1] = '\0';
        logNext = (logNext + 1) % LOG_LINES;
        if (logFilled < LOG_LINES) logFilled++;
    }
    file.close();
    logDirty = false;
}

void dumpLog() {
    Serial.println("--- log sesji ---");
    int start = (logFilled == LOG_LINES) ? logNext : 0;
    for (int i = 0; i < logFilled; i++) Serial.println(logRing[(start + i) % LOG_LINES]);
    Serial.println("---");
}

String logText() {
    String body;
    body.reserve((size_t)logFilled * (LOG_LEN + 1));
    int start = (logFilled == LOG_LINES) ? logNext : 0;
    for (int i = 0; i < logFilled; i++) {
        body += logRing[(start + i) % LOG_LINES];
        body += '\n';
    }
    if (!body.length()) body = "(pusty)\n";
    return body;
}

// Wołane z wątku Bluetooth, który już trzyma padLock.
void pushBtNoteLocked(const char *text) {
    strncpy(btNotes[btNoteW].text, text, sizeof(btNotes[btNoteW].text) - 1);
    btNotes[btNoteW].text[sizeof(btNotes[btNoteW].text) - 1] = '\0';
    btNoteW = (btNoteW + 1) % 8;
    if (btNoteW == btNoteR) btNoteR = (btNoteR + 1) % 8;
}

void addCors() {
    server.sendHeader("Access-Control-Allow-Origin", "*");
    server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void sendJson(int code, const String &body) {
    addCors();
    server.send(code, "application/json", body);
}

bool i2cPresent(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

void writeMotion(uint8_t reg, uint8_t value) {
    if (!motionOk) return;
    Wire.beginTransmission(MOTION_ADDR);
    Wire.write(reg);
    Wire.write(value);
    Wire.endTransmission();
}

void applyMotor(int channel, int speed) {
    if (channel < 1) channel = 1;
    if (channel > 2) channel = 2;
    if (speed > 127) speed = 127;
    if (speed < -127) speed = -127;
    writeMotion(0x20 + (channel - 1), (uint8_t)(int8_t)speed);
}

void stopMotors() {
    applyMotor(1, 0);
    applyMotor(2, 0);
}

void resetServoCache() {
    for (int i = 0; i < 4; i++) {
        sentServo[i] = -999;
        loggedServo[i] = -999;
        lastServoWriteAt[i] = 0;
    }
}

void applyServo(int channel, int angle) {
    if (channel < 1) channel = 1;
    if (channel > 4) channel = 4;
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    int idx = channel - 1;
    if (sentServo[idx] == angle) return;
    sentServo[idx] = angle;
    writeMotion((uint8_t)idx, (uint8_t)angle);
    unsigned long now = millis();
    bool step = lastServoWriteAt[idx] == 0 || now - lastServoWriteAt[idx] > 180;
    lastServoWriteAt[idx] = now;
    if (step || abs(angle - loggedServo[idx]) >= 12) {
        loggedServo[idx] = angle;
        char line[32];
        snprintf(line, sizeof(line), "SERVO %d %d", channel, angle);
        note(line);
    }
}

void beginFrame() {
    frameMotorSet[0] = false;
    frameMotorSet[1] = false;
}

void endFrame() {
    for (int i = 0; i < 2; i++) {
        int speed = frameMotorSet[i] ? frameMotor[i] : 0;
        applyMotor(i + 1, speed);
        lastMotorLog[i] = speed;
    }
    matrix.show();
}

void queueMotor(int channel, int speed) {
    if (channel < 1 || channel > 2) return;
    if (speed > 127) speed = 127;
    if (speed < -127) speed = -127;
    frameMotor[channel - 1] = speed;
    frameMotorSet[channel - 1] = true;
}

uint32_t colorOf(const char *name) {
    if (!strcmp(name, "RED")) return matrix.Color(255, 0, 0);
    if (!strcmp(name, "BLUE")) return matrix.Color(0, 90, 255);
    if (!strcmp(name, "YELLOW")) return matrix.Color(255, 190, 0);
    if (!strcmp(name, "PURPLE")) return matrix.Color(170, 0, 255);
    if (!strcmp(name, "ORANGE")) return matrix.Color(255, 90, 0);
    if (!strcmp(name, "WHITE")) return matrix.Color(255, 255, 255);
    return matrix.Color(0, 220, 40);
}

// Kurczak ma własne kolory i ignoruje pole color.
// 1 = żółty, 2 = pomarańcz (dziób w kolumnie 5 wierszu 3 i łapki), 0 = zgaszone.
static const uint8_t CHICKEN_PX[25] = {
    0, 1, 1, 0, 0,
    1, 1, 0, 1, 0,
    1, 1, 1, 1, 2,
    1, 1, 1, 1, 0,
    2, 0, 0, 2, 0
};

void drawIcon(const char *name, const char *colorName) {
    matrix.clear();
    if (name && !strcmp(name, "CHICKEN")) {
        for (int i = 0; i < NUM_LEDS; i++) {
            if (CHICKEN_PX[i] == 1) matrix.setPixelColor(i, matrix.Color(255, 190, 0));
            else if (CHICKEN_PX[i] == 2) matrix.setPixelColor(i, matrix.Color(255, 90, 0));
        }
        return;
    }
    const uint8_t *pixels = nullptr;
    for (size_t i = 0; i < sizeof(ICONS) / sizeof(ICONS[0]); i++) {
        if (!strcmp(ICONS[i].name, name)) {
            pixels = ICONS[i].pixels;
            break;
        }
    }
    uint32_t color = colorOf(colorName ? colorName : "GREEN");
    if (!pixels) return;
    for (int i = 0; i < NUM_LEDS; i++) {
        if (pixels[i]) matrix.setPixelColor(i, color);
    }
}

float getVar(const char *name) {
    if (!name || !name[0]) return 0;
    for (auto &slot : vars) {
        if (slot.used && !strcmp(slot.name, name)) return slot.value;
    }
    return 0;
}

void setVar(const char *name, float value) {
    if (!name || !name[0]) return;
    VarSlot *freeSlot = nullptr;
    for (auto &slot : vars) {
        if (slot.used && !strcmp(slot.name, name)) {
            slot.value = value;
            return;
        }
        if (!slot.used && !freeSlot) freeSlot = &slot;
    }
    if (!freeSlot) return;
    strncpy(freeSlot->name, name, sizeof(freeSlot->name) - 1);
    freeSlot->name[sizeof(freeSlot->name) - 1] = '\0';
    freeSlot->value = value;
    freeSlot->used = true;
}

bool padConnected() {
    return padSnap.connected;
}

int axisOf(const char *name) {
    if (!padSnap.connected || !name) return 0;
    int raw = 0;
    if (!strcmp(name, "L↔") || !strcmp(name, "LX")) raw = padSnap.axis[0];
    else if (!strcmp(name, "L↕") || !strcmp(name, "LY")) raw = padSnap.axis[1];
    else if (!strcmp(name, "R↔") || !strcmp(name, "RX")) raw = padSnap.axis[2];
    else if (!strcmp(name, "R↕") || !strcmp(name, "RY")) raw = padSnap.axis[3];
    if (abs(raw) < STICK_DEADZONE) return 0;
    return raw;
}

bool buttonOf(const char *name) {
    if (!name) return false;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (!strcmp(BTN_NAMES[i], name)) return btnStable[i];
    }
    return false;
}

void capturePad() {
    if (!padLock || xSemaphoreTake(padLock, pdMS_TO_TICKS(8)) != pdTRUE) return;
    bool connected = myController && myController->isConnected();
    padSnap.connected = connected;
    if (!connected) {
        memset(padSnap.rawBtn, 0, sizeof(padSnap.rawBtn));
        memset(padSnap.axis, 0, sizeof(padSnap.axis));
        padSnap.model[0] = '\0';
        padSnap.battery = 0;
    } else {
        strncpy(padSnap.model, myController->getModelName().c_str(), sizeof(padSnap.model) - 1);
        padSnap.model[sizeof(padSnap.model) - 1] = '\0';
        padSnap.battery = myController->battery();
        padSnap.axis[0] = myController->axisX();
        padSnap.axis[1] = myController->axisY();
        padSnap.axis[2] = myController->axisRX();
        padSnap.axis[3] = myController->axisRY();
        // Tryb S zgłasza układ Nintendo (A po prawej). Na obudowie Lite 2 litery są jak w Xboxie.
        bool nintendo = myController->getModel() == Controller::CONTROLLER_TYPE_SwitchProController;
        uint8_t dpad = myController->dpad();
        padSnap.rawBtn[0] = nintendo ? myController->b() : myController->a();
        padSnap.rawBtn[1] = nintendo ? myController->a() : myController->b();
        padSnap.rawBtn[2] = nintendo ? myController->y() : myController->x();
        padSnap.rawBtn[3] = nintendo ? myController->x() : myController->y();
        padSnap.rawBtn[4] = myController->l1();
        padSnap.rawBtn[5] = myController->r1();
        padSnap.rawBtn[6] = myController->l2();
        padSnap.rawBtn[7] = myController->r2();
        padSnap.rawBtn[8] = dpad & DPAD_UP;
        padSnap.rawBtn[9] = dpad & DPAD_DOWN;
        padSnap.rawBtn[10] = dpad & DPAD_LEFT;
        padSnap.rawBtn[11] = dpad & DPAD_RIGHT;
    }
    char pending[8][56];
    int pendingCount = 0;
    while (btNoteR != btNoteW && pendingCount < 8) {
        strncpy(pending[pendingCount], btNotes[btNoteR].text, 55);
        pending[pendingCount][55] = '\0';
        btNoteR = (btNoteR + 1) % 8;
        pendingCount++;
    }
    xSemaphoreGive(padLock);
    for (int i = 0; i < pendingCount; i++) {
        note(pending[i]);
        saveLog();
    }
}

void pollPadButtons() {
    unsigned long now = millis();
    if (!padSnap.connected) {
        for (int i = 0; i < BTN_COUNT; i++) {
            if (!btnStable[i] && !btnLastRaw[i]) continue;
            if (btnStable[i]) {
                char line[40];
                snprintf(line, sizeof(line), "BTN %s up", BTN_NAMES[i]);
                note(line);
            }
            btnStable[i] = false;
            btnLastRaw[i] = false;
            btnChangeAt[i] = now;
        }
        return;
    }
    for (int i = 0; i < BTN_COUNT; i++) {
        bool raw = padSnap.rawBtn[i];
        if (raw != btnLastRaw[i]) {
            unsigned long held = now - btnChangeAt[i];
            if (btnLastRaw[i] != btnStable[i] && held > 0 && held < BTN_DEBOUNCE_MS) {
                btnGlitchN[i]++;
                if (now - btnGlitchLogAt[i] > 400) {
                    char line[56];
                    snprintf(line, sizeof(line), "BTN %s glitch x%u %lums",
                             BTN_NAMES[i], (unsigned)btnGlitchN[i], held);
                    note(line);
                    btnGlitchN[i] = 0;
                    btnGlitchLogAt[i] = now;
                }
            }
            btnLastRaw[i] = raw;
            btnChangeAt[i] = now;
        } else if (raw != btnStable[i] && now - btnChangeAt[i] >= BTN_DEBOUNCE_MS) {
            btnStable[i] = raw;
            char line[40];
            snprintf(line, sizeof(line), "BTN %s %s", BTN_NAMES[i], raw ? "down" : "up");
            note(line);
        }
    }
}

float numOf(JsonVariant v);
bool truthOf(JsonVariant v);

float numOf(JsonVariant v) {
    if (v.isNull()) return 0;
    if (v.is<bool>()) return v.as<bool>() ? 1.0f : 0.0f;
    if (v.is<float>() || v.is<int>() || v.is<double>()) return v.as<float>();
    if (!v.is<JsonObject>()) return 0;
    JsonObject o = v.as<JsonObject>();
    const char *type = o["type"] | "";
    if (!strcmp(type, "number")) return o["value"] | 0.0f;
    if (!strcmp(type, "bool")) return (o["value"] | false) ? 1.0f : 0.0f;
    if (!strcmp(type, "axis")) return (float)axisOf(o["axis"] | "");
    if (!strcmp(type, "var")) return getVar(o["name"] | "");
    if (!strcmp(type, "map")) {
        float x = numOf(o["value"]);
        float in0 = numOf(o["in"][0]);
        float in1 = numOf(o["in"][1]);
        float out0 = numOf(o["out"][0]);
        float out1 = numOf(o["out"][1]);
        if (fabsf(in1 - in0) < 0.0001f) return out0;
        return out0 + ((x - in0) / (in1 - in0)) * (out1 - out0);
    }
    if (!strcmp(type, "arith")) {
        float a = numOf(o["a"]);
        float b = numOf(o["b"]);
        const char *op = o["op"] | "+";
        if (!strcmp(op, "-")) return a - b;
        if (!strcmp(op, "*")) return a * b;
        if (!strcmp(op, "/")) return fabsf(b) < 0.0001f ? 0 : a / b;
        return a + b;
    }
    return truthOf(v) ? 1.0f : 0.0f;
}

bool truthOf(JsonVariant v) {
    if (v.isNull()) return false;
    if (v.is<bool>()) return v.as<bool>();
    if (v.is<float>() || v.is<int>() || v.is<double>()) return fabsf(v.as<float>()) > 0.0001f;
    if (!v.is<JsonObject>()) return false;
    JsonObject o = v.as<JsonObject>();
    const char *type = o["type"] | "";
    if (!strcmp(type, "bool")) return o["value"] | false;
    if (!strcmp(type, "btn_pressed")) return buttonOf(o["btn"] | "");
    if (!strcmp(type, "atom_pressed")) return atomPressed;
    if (!strcmp(type, "pad_connected")) return padConnected();
    if (!strcmp(type, "not")) return !truthOf(o["value"]);
    if (!strcmp(type, "logic")) {
        bool a = truthOf(o["a"]);
        bool b = truthOf(o["b"]);
        return !strcmp(o["op"] | "and", "or") ? (a || b) : (a && b);
    }
    if (!strcmp(type, "compare")) {
        float a = numOf(o["a"]);
        float b = numOf(o["b"]);
        const char *op = o["op"] | "=";
        if (!strcmp(op, "<")) return a < b;
        if (!strcmp(op, ">")) return a > b;
        return fabsf(a - b) < 0.5f;
    }
    return fabsf(numOf(v)) > 0.0001f;
}

void runActions(JsonArray actions);

void runActions(JsonArray actions) {
    if (actions.isNull()) return;
    for (JsonObject action : actions) {
        const char *type = action["type"] | "";
        if (!strcmp(type, "motor")) {
            queueMotor(action["channel"] | 1, (int)lroundf(numOf(action["speed"])));
        } else if (!strcmp(type, "servo")) {
            applyServo(action["channel"] | 1, (int)lroundf(numOf(action["angle"])));
        } else if (!strcmp(type, "matrix")) {
            drawIcon(action["icon"] | "SMILE", action["color"] | "GREEN");
        } else if (!strcmp(type, "if")) {
            if (truthOf(action["condition"])) runActions(action["then"].as<JsonArray>());
        } else if (!strcmp(type, "if_else")) {
            if (truthOf(action["condition"])) runActions(action["then"].as<JsonArray>());
            else runActions(action["else"].as<JsonArray>());
        } else if (!strcmp(type, "var_set")) {
            setVar(action["name"] | "", numOf(action["value"]));
        } else if (!strcmp(type, "var_change")) {
            const char *name = action["name"] | "";
            setVar(name, getVar(name) + numOf(action["delta"]));
        }
    }
}

void runProgram() {
    beginFrame();
    JsonArray loops = program["loops"].as<JsonArray>();
    for (JsonObject loop : loops) {
        JsonVariant cond = loop["while"];
        if (cond.isNull() || truthOf(cond)) runActions(loop["actions"].as<JsonArray>());
    }
    endFrame();
}

bool loadProgramText(const char *text) {
    JsonDocument next;
    DeserializationError err = deserializeJson(next, text);
    if (err || !next["loops"].is<JsonArray>()) {
        Serial.printf("JSON odrzucony: %s\n", err.c_str());
        return false;
    }
    program = next;
    memset(vars, 0, sizeof(vars));
    resetServoCache();
    stopMotors();
    return true;
}

void loadStoredOrDemo() {
    prefs.begin("atom", true);
    String saved = prefs.getString("prog", "");
    prefs.end();
    if (saved.length() > 0 && loadProgramText(saved.c_str())) {
        Serial.printf("Program z pamieci, %u B\n%s\n", (unsigned)saved.length(), saved.c_str());
        return;
    }
    loadProgramText(DEMO_JSON);
    Serial.println("Program demo: galka L gora/dol -> silnik M1, przycisk A -> serce");
}

void saveProgram(const String &body) {
    prefs.begin("atom", false);
    prefs.putString("prog", body);
    prefs.end();
}

void handleStatus() {
    char volt[16];
    if (batteryVolts >= 2.0f && batteryVolts <= 5.2f) snprintf(volt, sizeof(volt), "%.2f", batteryVolts);
    else snprintf(volt, sizeof(volt), "null");
    char ip[16] = "";
    if (WiFi.status() == WL_CONNECTED) {
        strncpy(ip, WiFi.localIP().toString().c_str(), sizeof(ip) - 1);
    }
    char model[32] = "";
    char padBat[8] = "null";
    if (padConnected()) {
        strncpy(model, padSnap.model, sizeof(model) - 1);
        // 0 = nieznany, 1 = pusta, 255 = pełna.
        uint8_t raw = (uint8_t)padSnap.battery;
        if (raw > 0) snprintf(padBat, sizeof(padBat), "%u", (unsigned)((raw - 1) * 100 / 254));
    }
    char body[320];
    snprintf(body, sizeof(body),
             "{\"pad\":%s,\"model\":%s%s%s,\"padBattery\":%s,\"voltage\":%s,\"motion\":%s,\"ssid\":\"Atom-Studio\",\"ip\":%s%s%s}",
             padConnected() ? "true" : "false",
             model[0] ? "\"" : "",
             model[0] ? model : "null",
             model[0] ? "\"" : "",
             padBat,
             volt,
             motionOk ? "true" : "false",
             ip[0] ? "\"" : "",
             ip[0] ? ip : "null",
             ip[0] ? "\"" : "");
    sendJson(200, body);
}

void handleUpload() {
    if (!server.hasArg("plain")) {
        sendJson(400, "{\"ok\":false,\"error\":\"empty\"}");
        return;
    }
    String body = server.arg("plain");
    if (body.length() > 12000) {
        sendJson(413, "{\"ok\":false,\"error\":\"too_big\"}");
        return;
    }
    if (!loadProgramText(body.c_str())) {
        sendJson(400, "{\"ok\":false,\"error\":\"json\"}");
        return;
    }
    saveProgram(body);
    Serial.printf("Program wgrany, %u B\n", (unsigned)body.length());
    sendJson(200, "{\"ok\":true}");
}

void handleProgram() {
    String body;
    serializeJson(program, body);
    if (!body.length()) body = "{\"loops\":[]}";
    sendJson(200, body);
}

void handleOptions() {
    addCors();
    server.send(204);
}

void handleLog() {
    addCors();
    server.send(200, "text/plain; charset=utf-8", logText());
}

void handleEditorRoot() {
    if (!editorOk) {
        server.send(503, "text/plain", "Edytor nie jest wgrany");
        return;
    }
    File file = LittleFS.open("/index.html", "r");
    if (!file) {
        server.send(503, "text/plain", "Brak index.html");
        return;
    }
    server.sendHeader("Cache-Control", "no-cache");
    server.streamFile(file, "text/html");
    file.close();
}

void readBattery() {
    if (!inaOk) return;
    Wire.beginTransmission(INA_ADDR);
    Wire.write(0x02);
    if (Wire.endTransmission() != 0) return;
    if (Wire.requestFrom(INA_ADDR, (uint8_t)2) != 2) return;
    uint16_t raw = ((uint16_t)Wire.read() << 8) | Wire.read();
    batteryVolts = raw * 0.00125f;
}

void pollButton() {
    static unsigned long downSince = 0;
    static bool forgot = false;
    bool down = digitalRead(BUTTON_PIN) == LOW;
    if (down) {
        if (downSince == 0) downSince = millis();
        if (!forgot && millis() - downSince > 2500) {
            note("BT forget");
            forgetBtRequested = true;
            forgot = true;
            matrixHoldUntil = millis() + 700;
            stopMotors();
            matrix.fill(matrix.Color(160, 0, 200), 0, NUM_LEDS);
            matrix.show();
        }
    } else {
        downSince = 0;
        forgot = false;
    }
    atomPressed = down && downSince != 0 && (millis() - downSince > 30) && !forgot;
}

void onConnectedController(ControllerPtr ctl) {
    if (myController != nullptr) return;
    myController = ctl;
    ctl->setPlayerLEDs(0x01);
    padConnectedAt = millis();
    padSawData = false;
    // Skanowanie w trakcie gry zjada radio i zrywa tryb D.
    BP32.enableNewBluetoothConnections(false);
    char line[56];
    snprintf(line, sizeof(line), "PAD on %s", ctl->getModelName().c_str());
    pushBtNoteLocked(line);
}

void onDisconnectedController(ControllerPtr ctl) {
    if (myController != ctl) return;
    unsigned long dur = padConnectedAt ? (millis() - padConnectedAt) / 1000 : 0;
    myController = nullptr;
    stopMotorsRequested = true;
    char line[56];
    snprintf(line, sizeof(line), "PAD off po %lus data=%d", dur, padSawData ? 1 : 0);
    padSawData = false;
    pushBtNoteLocked(line);
    BP32.enableNewBluetoothConnections(true);
}

void btTask(void *) {
    for (;;) {
        if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (forgetBtRequested) {
                forgetBtRequested = false;
                BP32.forgetBluetoothKeys();
                BP32.enableNewBluetoothConnections(true);
            }
            BP32.update();
            if (myController && myController->isConnected() && myController->hasData()) {
                padSawData = true;
            }
            xSemaphoreGive(padLock);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\nAtom Studio start");

    pinMode(BUTTON_PIN, INPUT);
    matrix.begin();
    matrix.setBrightness(26); // 10% z 255
    matrix.clear();
    matrix.show();

    Wire.begin(25, 21);
    Wire.setClock(100000);
    motionOk = i2cPresent(MOTION_ADDR);
    inaOk = i2cPresent(INA_ADDR);
    Serial.printf("Baza ruchu (0x38): %s, bateria (0x40): %s\n",
                  motionOk ? "tak" : "brak",
                  inaOk ? "tak" : "brak");
    if (inaOk) {
        Wire.beginTransmission(INA_ADDR);
        Wire.write(0x00);
        Wire.write(0x41);
        Wire.write(0x27);
        Wire.endTransmission();
    }
    stopMotors();

    BP32.setup(&onConnectedController, &onDisconnectedController);

    WiFi.mode(WIFI_AP_STA);
    // Uśpienie modemu urywa Bluetooth w trakcie gry, szczególnie tryb D.
    WiFi.setSleep(false);
    // Radio zostaje przy padzie także po połączeniu. Edytor i tak odpytuje rzadko.
    esp_coex_preference_set(ESP_COEX_PREFER_BT);
    WiFi.setAutoReconnect(true);
    WiFi.setHostname("atom");
    WiFi.softAP(AP_SSID);
    WiFi.setSleep(false);
    Serial.printf("Wi-Fi %s  http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
    if (WIFI_SSID[0]) {
        WiFi.begin(WIFI_SSID, WIFI_PASS);
        Serial.printf("Lacze z %s...\n", WIFI_SSID);
    }
    if (MDNS.begin("atom")) Serial.println("mDNS: http://atom.local");
    BP32.enableNewBluetoothConnections(true);

    editorOk = LittleFS.begin(false);
    Serial.println(editorOk ? "Edytor jest w pamieci Atoma" : "Brak edytora w pamieci Atoma");
    loadLog();
    dumpLog();
    note("START");

    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/status", HTTP_OPTIONS, handleOptions);
    server.on("/api/upload", HTTP_POST, handleUpload);
    server.on("/api/upload", HTTP_OPTIONS, handleOptions);
    server.on("/api/program", HTTP_GET, handleProgram);
    server.on("/api/program", HTTP_OPTIONS, handleOptions);
    server.on("/api/log", HTTP_GET, handleLog);
    server.on("/api/log", HTTP_OPTIONS, handleOptions);
    server.on("/", HTTP_GET, handleEditorRoot);
    if (editorOk) server.serveStatic("/", LittleFS, "/");
    server.begin();

    loadStoredOrDemo();
    padLock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(btTask, "bt", 8192, nullptr, 3, nullptr, 1);
    Serial.println("Szukam pada 8BitDo (tryb S lub D, przycisk parowania 3 s)");
}

void serviceHomeWifi() {
    if (!WIFI_SSID[0]) return;
    static bool announced = false;
    static unsigned long lastTry = 0;
    if (WiFi.status() == WL_CONNECTED) {
        if (!announced) {
            announced = true;
            char line[48];
            snprintf(line, sizeof(line), "WIFI on %s", WiFi.localIP().toString().c_str());
            note(line);
            Serial.printf("Domowe Wi-Fi: http://%s/\n", WiFi.localIP().toString().c_str());
            MDNS.end();
            if (MDNS.begin("atom")) Serial.println("mDNS: http://atom.local");
        }
        return;
    }
    if (announced) {
        announced = false;
        note("WIFI off");
        Serial.println("Domowe Wi-Fi zerwane");
    }
    unsigned long now = millis();
    if (now - lastTry < 8000) return;
    lastTry = now;
    WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void loop() {
    server.handleClient();
    if (stopMotorsRequested) {
        stopMotorsRequested = false;
        stopMotors();
    }
    capturePad();
    pollPadButtons();
    pollButton();
    serviceHomeWifi();

    static unsigned long lastTick = 0;
    static unsigned long lastVolt = 0;
    static unsigned long lastLog = 0;
    unsigned long now = millis();

    if (now - lastTick >= 20) {
        lastTick = now;
        // Długie wciśnięcie trzyma fioletowy błysk. Inaczej pętle chodzą także bez pada.
        if (now >= matrixHoldUntil) runProgram();
    }
    if (now - lastVolt >= 1000) {
        lastVolt = now;
        readBattery();
    }
    if (now - lastLog >= 3000) {
        lastLog = now;
        saveLog();
        bool saw = false;
        if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(8)) == pdTRUE) {
            saw = padSawData;
            padSawData = false;
            xSemaphoreGive(padLock);
        }
        int glitches = 0;
        for (int i = 0; i < BTN_COUNT; i++) glitches += btnGlitchN[i];
        Serial.printf("pad=%d model=%s data=%d lx=%d ly=%d A=%d bat=%d M1=%d sv=%d glitch=%d wifi=%s\n",
                      padSnap.connected ? 1 : 0,
                      padSnap.model[0] ? padSnap.model : "-",
                      saw ? 1 : 0,
                      padSnap.axis[0],
                      padSnap.axis[1],
                      btnStable[0] ? 1 : 0,
                      padSnap.battery,
                      lastMotorLog[0],
                      sentServo[0] < 0 ? -1 : sentServo[0],
                      glitches,
                      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "szukam");
    }
}
