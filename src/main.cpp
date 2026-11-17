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
#include <math.h>
#include <SparkFun_BMI270_Arduino_Library.h>
#include "esp_coexist.h"
#include "esp_wifi.h"
#include <freertos/semphr.h>

#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#else
struct WifiCred {
    const char *ssid;
    const char *pass;
};
static const WifiCred WIFI_NETWORKS[] = {{nullptr, nullptr}};
static const size_t WIFI_NETWORK_COUNT = 0;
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
static const uint8_t IMU_ADDR = 0x68;

static const char *AP_SSID = "Atom-Studio";

// Ten sam program, co startowy w edytorze: zielona kropka, przycisk Atoma zamienia ją w czerwone serce.
static const char DEMO_JSON[] = R"json({
  "loops": [
    {
      "while": {"type": "bool", "value": true},
      "actions": [
        {
          "type": "if_else",
          "condition": {"type": "atom_pressed"},
          "then": [{"type": "matrix", "icon": "HEART", "color": "RED"}],
          "else": [{"type": "matrix", "icon": "DOT", "color": "GREEN"}]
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

static const char *PROGRAM_PATH = "/program.json";
static const char *PROGRAM_TMP_PATH = "/program.tmp";
static const size_t MAX_PROGRAM_BYTES = 12000;
static const size_t MAX_NVS_FALLBACK_BYTES = 3800;
static const size_t MIN_FS_MARGIN_BYTES = 8192;

bool editorOk = false;
bool progSaved = false;
size_t ramProgBytes = 0;
char ramProgHash[9] = "";
size_t savedProgBytes = 0;
char savedProgHash[9] = "";
size_t cachedFsTotal = 0;
size_t cachedFsFree = 0;
bool motionOk = false;
bool inaOk = false;
bool imuOk = false;
bool imuIsBmi270 = false;
bool atomPressed = false;
// Przechylenie X/Y (stopnie) z filtrem accel+gyro; Z = odchylenie od pionu.
float tiltDeg[3];
float gyroDps[3];
bool imuAngleReady = false;
unsigned long imuLastUs = 0;
BMI270 bmi270;
// Czas od poprzedniego przebiegu programu (s). Do prędkość += a * tick.
float loopTickSec = 0.01f;
bool programUsesImu = false;
bool matrixDirty = true;
size_t homeNetIndex = 0;
float batteryVolts = -1;
float batteryAmps = 0;  // INA226: po korekcie znaku + = ładowanie (Rshunt 0.02 Ω)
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
int sentMotor[2] = {-999, -999};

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
// Krótsze niż tyle milisekund ląduje w logu jako glitch. Stanu przycisku to nie wstrzymuje.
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
void updateFsStats();

void noteToRing(const char *msg, bool toSerial) {
    snprintf(logRing[logNext], LOG_LEN, "%lu %s", millis(), msg);
    if (toSerial) Serial.println(logRing[logNext]);
    logNext = (logNext + 1) % LOG_LINES;
    if (logFilled < LOG_LINES) logFilled++;
    logDirty = true;
}

void note(const char *msg) {
    // Przy padzie zero UART — USB-Serial + monitor z Maca potrafią zjeść timing BT
    // (dziś na baterii bez USB śmigało; przy wpiętym USB były lagi).
    noteToRing(msg, !padSnap.connected);
}

void saveLog() {
    if (!logDirty || !editorOk) return;
    File file = LittleFS.open("/session.log", "w");
    if (!file) return;
    int start = (logFilled == LOG_LINES) ? logNext : 0;
    for (int i = 0; i < logFilled; i++) file.println(logRing[(start + i) % LOG_LINES]);
    file.close();
    logDirty = false;
    updateFsStats();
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
    Serial.println("--- log sesji (ostatnie) ---");
    const int show = logFilled < 40 ? logFilled : 40;
    int start = (logFilled == LOG_LINES) ? logNext : 0;
    start = (start + (logFilled - show) + LOG_LINES) % LOG_LINES;
    for (int i = 0; i < show; i++) Serial.println(logRing[(start + i) % LOG_LINES]);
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

void pushBtNote(const char *text) {
    if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(10)) != pdTRUE) return;
    strncpy(btNotes[btNoteW].text, text, sizeof(btNotes[btNoteW].text) - 1);
    btNotes[btNoteW].text[sizeof(btNotes[btNoteW].text) - 1] = '\0';
    btNoteW = (btNoteW + 1) % 8;
    if (btNoteW == btNoteR) btNoteR = (btNoteR + 1) % 8;
    if (padLock) xSemaphoreGive(padLock);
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

bool imuWrite(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(IMU_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

bool imuReadBytes(uint8_t reg, uint8_t *buf, uint8_t n) {
    Wire.beginTransmission(IMU_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(true) != 0) return false;
    uint8_t got = Wire.requestFrom((int)IMU_ADDR, (int)n);
    if (got != n) return false;
    for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
    return true;
}

void scanI2c() {
    Serial.print("I2C:");
    int found = 0;
    for (uint8_t addr = 1; addr < 127; addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission() == 0) {
            Serial.printf(" 0x%02X", addr);
            found++;
        }
    }
    if (!found) Serial.print(" (brak)");
    Serial.println();
}

void updateTiltFromAccelGyro(float fax, float fay, float faz) {
    float accelX = atan2f(fay, faz) * 57.2957795f;
    float accelY = atan2f(-fax, sqrtf(fay * fay + faz * faz)) * 57.2957795f;
    float accelZ = atan2f(sqrtf(fax * fax + fay * fay), faz) * 57.2957795f;

    unsigned long now = micros();
    float dt = imuLastUs ? (now - imuLastUs) * 1e-6f : 0.01f;
    if (dt <= 0.0f || dt > 0.2f) dt = 0.01f;
    imuLastUs = now;

    if (!imuAngleReady) {
        tiltDeg[0] = accelX;
        tiltDeg[1] = accelY;
        tiltDeg[2] = accelZ;
        imuAngleReady = true;
    } else {
        // Filtr komplementarny: żyro trzyma dynamikę, accel poprawia dryf.
        tiltDeg[0] = 0.98f * (tiltDeg[0] + gyroDps[0] * dt) + 0.02f * accelX;
        tiltDeg[1] = 0.98f * (tiltDeg[1] + gyroDps[1] * dt) + 0.02f * accelY;
        tiltDeg[2] = 0.90f * tiltDeg[2] + 0.10f * accelZ;
    }
}

bool initMpu6886() {
    imuWrite(0x6B, 0x00);
    delay(10);
    imuWrite(0x6B, 0x80);
    delay(100);
    imuWrite(0x6B, 0x01);
    delay(10);
    uint8_t who = 0;
    if (!imuReadBytes(0x75, &who, 1)) return false;
    if (who != 0x19 && who != 0x68) return false;
    imuWrite(0x1C, 0x10); // ±8 g
    imuWrite(0x1B, 0x18); // ±2000 °/s
    imuWrite(0x1A, 0x01);
    imuWrite(0x19, 0x05);
    Serial.printf("IMU MPU6886 OK (WHO=0x%02X)\n", who);
    return true;
}

bool initImu() {
    imuIsBmi270 = false;
    uint8_t chip = 0;
    if (!imuReadBytes(0x00, &chip, 1)) {
        Serial.println("IMU: brak 0x68");
        return false;
    }
    // Nowsze Atomy mają BMI270 (CHIP_ID=0x24), starsze MPU6886.
    if (chip == 0x24) {
        if (bmi270.beginI2C(IMU_ADDR, Wire) != BMI2_OK) {
            Serial.println("IMU BMI270: init fail");
            return false;
        }
        imuIsBmi270 = true;
        Serial.println("IMU BMI270 OK");
        return true;
    }
    if (initMpu6886()) return true;
    Serial.printf("IMU nieznany (0x00=0x%02X)\n", chip);
    return false;
}

void pollImu() {
    if (!imuOk) return;
    float fax, fay, faz;
    if (imuIsBmi270) {
        if (bmi270.getSensorData() != BMI2_OK) return;
        fax = bmi270.data.accelX;
        fay = bmi270.data.accelY;
        faz = bmi270.data.accelZ;
        gyroDps[0] = bmi270.data.gyroX;
        gyroDps[1] = bmi270.data.gyroY;
        gyroDps[2] = bmi270.data.gyroZ;
    } else {
        uint8_t raw[14];
        if (!imuReadBytes(0x3B, raw, 14)) return;
        int16_t ax = (int16_t)((raw[0] << 8) | raw[1]);
        int16_t ay = (int16_t)((raw[2] << 8) | raw[3]);
        int16_t az = (int16_t)((raw[4] << 8) | raw[5]);
        int16_t gx = (int16_t)((raw[8] << 8) | raw[9]);
        int16_t gy = (int16_t)((raw[10] << 8) | raw[11]);
        int16_t gz = (int16_t)((raw[12] << 8) | raw[13]);
        fax = ax / 4096.0f;
        fay = ay / 4096.0f;
        faz = az / 4096.0f;
        gyroDps[0] = gx / 16.4f;
        gyroDps[1] = gy / 16.4f;
        gyroDps[2] = gz / 16.4f;
    }
    updateTiltFromAccelGyro(fax, fay, faz);
}

float tiltOf(const char *axis) {
    if (!imuOk) return 0;
    if (!strcmp(axis, "X")) return tiltDeg[0];
    if (!strcmp(axis, "Y")) return tiltDeg[1];
    if (!strcmp(axis, "Z")) return tiltDeg[2];
    return 0;
}

float gyroOf(const char *axis) {
    if (!imuOk) return 0;
    if (!strcmp(axis, "X")) return gyroDps[0];
    if (!strcmp(axis, "Y")) return gyroDps[1];
    if (!strcmp(axis, "Z")) return gyroDps[2];
    return 0;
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
    int idx = channel - 1;
    if (sentMotor[idx] == speed) return;
    sentMotor[idx] = speed;
    writeMotion(0x20 + idx, (uint8_t)(int8_t)speed);
}

void stopMotors() {
    applyMotor(1, 0);
    applyMotor(2, 0);
}

void resetServoCache() {
    for (int i = 0; i < 4; i++) {
        sentServo[i] = -999;
        loggedServo[i] = -999;
    }
    sentMotor[0] = sentMotor[1] = -999;
}

void applyServo(int channel, int angle) {
    if (channel < 1) channel = 1;
    if (channel > 4) channel = 4;
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    int idx = channel - 1;
    if (sentServo[idx] == angle) return;
    // I2C od razu przy każdej zmianie kąta — bez żadnego throttle.
    sentServo[idx] = angle;
    writeMotion((uint8_t)idx, (uint8_t)angle);
    if (loggedServo[idx] != angle) {
        loggedServo[idx] = angle;
        char line[32];
        snprintf(line, sizeof(line), "SERVO %d %d", channel, angle);
        // Do ringa (/api/log) każda zmiana; Serial pomijamy — przy gałce 200 Hz
        // println blokowałby pętlę i dawał „czasem lag”.
        noteToRing(line, false);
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
    // NeoPixel show() blokuje przerwania — bez pada od razu; z padem max co ~80 ms,
    // żeby przycisk pada nadal zmieniał matrycę, a BT nie dostawał show co 5 ms.
    if (!matrixDirty) return;
    static unsigned long lastMatrixShow = 0;
    unsigned long t = millis();
    if (padSnap.connected && t - lastMatrixShow < 80) return;
    matrix.show();
    matrixDirty = false;
    lastMatrixShow = t;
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
    static char lastName[24] = "";
    static char lastColor[16] = "";
    const char *n = name ? name : "";
    const char *c = colorName ? colorName : "GREEN";
    if (!strcmp(lastName, n) && !strcmp(lastColor, c) && !matrixDirty) return;
    strncpy(lastName, n, sizeof(lastName) - 1);
    lastName[sizeof(lastName) - 1] = '\0';
    strncpy(lastColor, c, sizeof(lastColor) - 1);
    lastColor[sizeof(lastColor) - 1] = '\0';

    matrix.clear();
    if (n[0] && !strcmp(n, "CHICKEN")) {
        for (int i = 0; i < NUM_LEDS; i++) {
            if (CHICKEN_PX[i] == 1) matrix.setPixelColor(i, matrix.Color(255, 190, 0));
            else if (CHICKEN_PX[i] == 2) matrix.setPixelColor(i, matrix.Color(255, 90, 0));
        }
        matrixDirty = true;
        return;
    }
    const uint8_t *pixels = nullptr;
    for (size_t i = 0; i < sizeof(ICONS) / sizeof(ICONS[0]); i++) {
        if (!strcmp(ICONS[i].name, n)) {
            pixels = ICONS[i].pixels;
            break;
        }
    }
    uint32_t color = colorOf(c);
    if (!pixels) {
        matrixDirty = true;
        return;
    }
    for (int i = 0; i < NUM_LEDS; i++) {
        if (pixels[i]) matrix.setPixelColor(i, color);
    }
    matrixDirty = true;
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
    if (!strcmp(name, "L↔") || !strcmp(name, "LX")) return padSnap.axis[0];
    if (!strcmp(name, "L↕") || !strcmp(name, "LY")) return padSnap.axis[1];
    if (!strcmp(name, "R↔") || !strcmp(name, "RX")) return padSnap.axis[2];
    if (!strcmp(name, "R↕") || !strcmp(name, "RY")) return padSnap.axis[3];
    return 0;
}

bool buttonOf(const char *name) {
    if (!name) return false;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (!strcmp(BTN_NAMES[i], name)) return btnStable[i];
    }
    return false;
}

// Snapshot pada — wołane z btTask zaraz po BP32.update(), pod padLock.
void snapshotPadFromController() {
    bool connected = myController && myController->isConnected();
    padSnap.connected = connected;
    if (!connected) {
        memset(padSnap.rawBtn, 0, sizeof(padSnap.rawBtn));
        memset(padSnap.axis, 0, sizeof(padSnap.axis));
        padSnap.model[0] = '\0';
        padSnap.battery = 0;
        return;
    }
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

void drainBtNotes() {
    if (!padLock || xSemaphoreTake(padLock, pdMS_TO_TICKS(2)) != pdTRUE) return;
    char pending[8][56];
    int pendingCount = 0;
    while (btNoteR != btNoteW && pendingCount < 8) {
        strncpy(pending[pendingCount], btNotes[btNoteR].text, 55);
        pending[pendingCount][55] = '\0';
        btNoteR = (btNoteR + 1) % 8;
        pendingCount++;
    }
    xSemaphoreGive(padLock);
    for (int i = 0; i < pendingCount; i++) note(pending[i]);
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
        if (raw == btnLastRaw[i]) continue;
        unsigned long held = now - btnChangeAt[i];
        if (held > 0 && held < BTN_DEBOUNCE_MS) {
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
        btnStable[i] = raw;
        char line[40];
        snprintf(line, sizeof(line), "BTN %s %s", BTN_NAMES[i], raw ? "down" : "up");
        note(line);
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
    if (!strcmp(type, "tilt")) return tiltOf(o["axis"] | "Y");
    if (!strcmp(type, "gyro")) return gyroOf(o["axis"] | "Y");
    if (!strcmp(type, "tick")) return loopTickSec;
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

bool loadProgramText(const char *text, bool *outNoMemory = nullptr) {
    if (outNoMemory) *outNoMemory = false;
    JsonDocument next;
    DeserializationError err = deserializeJson(next, text);
    if (err || !next["loops"].is<JsonArray>()) {
        if (outNoMemory && err == DeserializationError::NoMemory) *outNoMemory = true;
        Serial.printf("JSON odrzucony: %s\n", err.c_str());
        return false;
    }
    program = std::move(next);
    memset(vars, 0, sizeof(vars));
    resetServoCache();
    stopMotors();
    // Szybki skan JSON — bez IMU I2C nie bije po radiu BT.
    programUsesImu = text && (strstr(text, "\"tilt\"") || strstr(text, "\"gyro\""));
    return true;
}

void restorePreviousProgram() {
    if (editorOk && LittleFS.exists(PROGRAM_PATH)) {
        File oldFile = LittleFS.open(PROGRAM_PATH, "r");
        if (oldFile) {
            program.clear();
            DeserializationError err = deserializeJson(program, oldFile);
            oldFile.close();
            if (!err && program["loops"].is<JsonArray>()) {
                return;
            }
        }
    }
    loadProgramText(DEMO_JSON);
}

uint32_t fnv1a32(const uint8_t *data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

void formatHash32(uint32_t h, char out[9]) {
    snprintf(out, 9, "%08x", (unsigned)h);
}

void updateFsStats() {
    if (!editorOk) {
        cachedFsTotal = 0;
        cachedFsFree = 0;
        return;
    }
    size_t total = LittleFS.totalBytes();
    size_t used = LittleFS.usedBytes();
    cachedFsTotal = total;
    cachedFsFree = (total > used) ? (total - used) : 0;
}

bool readFileToString(const char *path, String &out) {
    if (!editorOk) return false;
    File file = LittleFS.open(path, "r");
    if (!file || file.isDirectory()) {
        if (file) file.close();
        return false;
    }
    size_t sz = file.size();
    if (sz == 0 || sz > MAX_PROGRAM_BYTES) {
        file.close();
        return false;
    }
    out = "";
    if (!out.reserve(sz + 1)) {
        file.close();
        return false;
    }
    uint8_t buf[256];
    size_t total = 0;
    while (total < sz) {
        size_t chunk = sz - total;
        if (chunk > sizeof(buf)) chunk = sizeof(buf);
        size_t got = file.read(buf, chunk);
        if (got == 0) break;
        if (!out.concat(buf, (unsigned int)got)) {
            file.close();
            out = "";
            return false;
        }
        total += got;
    }
    file.close();
    if (total != sz) {
        out = "";
        return false;
    }
    return true;
}

void clearLegacyNvsProgram() {
    bool hasOld = false;
    if (prefs.begin("atom", true)) {
        hasOld = prefs.isKey("prog");
        prefs.end();
    }
    if (hasOld && prefs.begin("atom", false)) {
        prefs.remove("prog");
        prefs.end();
        Serial.println("Usunieto stary klucz prog z NVS");
    }
}

bool saveProgram(const String &body, String &errOut) {
    const size_t len = body.length();
    const uint32_t expectedHash = fnv1a32((const uint8_t *)body.c_str(), len);

    if (!editorOk) {
        editorOk = LittleFS.begin(false);
    }

    if (editorOk) {
        updateFsStats();
        if (cachedFsFree < len + MIN_FS_MARGIN_BYTES) {
            errOut = "no_space";
            return false;
        }
        if (LittleFS.exists(PROGRAM_TMP_PATH)) {
            LittleFS.remove(PROGRAM_TMP_PATH);
        }
        File tmp = LittleFS.open(PROGRAM_TMP_PATH, "w");
        if (!tmp) {
            errOut = "tmp_open_failed";
            return false;
        }
        size_t written = tmp.write((const uint8_t *)body.c_str(), len);
        tmp.flush();
        tmp.close();
        if (written != len) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            updateFsStats();
            errOut = (cachedFsFree < len + MIN_FS_MARGIN_BYTES) ? "no_space" : "tmp_write_incomplete";
            return false;
        }

        // Weryfikacja rozmiaru i pełnego odczytu strumieniowo bez alokacji dużego bufora w RAM.
        File check = LittleFS.open(PROGRAM_TMP_PATH, "r");
        if (!check || check.size() != len) {
            if (check) check.close();
            LittleFS.remove(PROGRAM_TMP_PATH);
            errOut = "tmp_verify_size";
            return false;
        }
        uint8_t buf[256];
        size_t totalRead = 0;
        uint32_t readHash = 2166136261u;
        while (totalRead < len) {
            size_t chunk = len - totalRead;
            if (chunk > sizeof(buf)) chunk = sizeof(buf);
            size_t got = check.read(buf, chunk);
            if (got == 0) break;
            for (size_t i = 0; i < got; i++) {
                readHash ^= buf[i];
                readHash *= 16777619u;
            }
            totalRead += got;
        }
        check.close();
        if (totalRead != len || readHash != expectedHash) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            errOut = "tmp_verify_hash";
            return false;
        }

        bool renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
        if (!renamed && LittleFS.exists(PROGRAM_PATH)) {
            LittleFS.remove(PROGRAM_PATH);
            renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
        }
        if (!renamed) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            errOut = "rename_failed";
            return false;
        }

        File fin = LittleFS.open(PROGRAM_PATH, "r");
        if (!fin || fin.size() != len) {
            if (fin) fin.close();
            errOut = "final_stat_failed";
            return false;
        }
        fin.close();

        savedProgBytes = len;
        formatHash32(expectedHash, savedProgHash);
        progSaved = true;
        updateFsStats();
        return true;
    }

    // Fallback awaryjny do NVS wyłącznie gdy LittleFS nie jest zamontowany.
    if (len > MAX_NVS_FALLBACK_BYTES) {
        errOut = "littlefs_unavailable_too_big_for_nvs";
        return false;
    }
    if (!prefs.begin("atom", false)) {
        errOut = "littlefs_and_nvs_unavailable";
        return false;
    }
    size_t written = prefs.putString("prog", body);
    String verify = prefs.getString("prog", "");
    prefs.end();
    if (written != len || verify.length() != len || verify != body) {
        if (verify.length() > 0) {
            savedProgBytes = verify.length();
            formatHash32(fnv1a32((const uint8_t *)verify.c_str(), verify.length()), savedProgHash);
        }
        errOut = "nvs_no_space";
        return false;
    }
    savedProgBytes = len;
    formatHash32(expectedHash, savedProgHash);
    progSaved = true;
    return true;
}

void loadStoredOrDemo() {
    if (editorOk) {
        String saved;
        if (readFileToString(PROGRAM_PATH, saved) && loadProgramText(saved.c_str())) {
            if (LittleFS.exists(PROGRAM_TMP_PATH)) {
                LittleFS.remove(PROGRAM_TMP_PATH);
            }
            uint32_t h = fnv1a32((const uint8_t *)saved.c_str(), saved.length());
            ramProgBytes = savedProgBytes = saved.length();
            formatHash32(h, ramProgHash);
            strcpy(savedProgHash, ramProgHash);
            progSaved = true;
            clearLegacyNvsProgram();
            updateFsStats();
            note("PROG boot littlefs");
            Serial.printf("Program z LittleFS, %u B (%s)\n%s\n",
                          (unsigned)saved.length(), ramProgHash, saved.c_str());
            return;
        }

        // Odzyskanie z /program.tmp, jeśli zasilanie padło w trakcie podmiany pliku.
        if (LittleFS.exists(PROGRAM_TMP_PATH)) {
            if (readFileToString(PROGRAM_TMP_PATH, saved) && loadProgramText(saved.c_str())) {
                bool renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
                if (!renamed && LittleFS.exists(PROGRAM_PATH)) {
                    LittleFS.remove(PROGRAM_PATH);
                    renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
                }
                uint32_t h = fnv1a32((const uint8_t *)saved.c_str(), saved.length());
                ramProgBytes = saved.length();
                formatHash32(h, ramProgHash);
                if (renamed) {
                    savedProgBytes = saved.length();
                    strcpy(savedProgHash, ramProgHash);
                    progSaved = true;
                    clearLegacyNvsProgram();
                    note("PROG recovered tmp->FS");
                } else {
                    savedProgBytes = 0;
                    savedProgHash[0] = '\0';
                    progSaved = false;
                    note("PROG boot tmp (rename fail)");
                }
                updateFsStats();
                Serial.printf("Program odzyskany z tmp, %u B (%s)\n", (unsigned)saved.length(), ramProgHash);
                return;
            }
            LittleFS.remove(PROGRAM_TMP_PATH);
        }
    }

    // Kompatybilność wsteczna i migracja ze starego klucza NVS ("atom"/"prog").
    String legacy;
    if (prefs.begin("atom", true)) {
        if (prefs.isKey("prog")) {
            legacy = prefs.getString("prog", "");
        }
        prefs.end();
    }
    if (legacy.length() > 0 && loadProgramText(legacy.c_str())) {
        uint32_t h = fnv1a32((const uint8_t *)legacy.c_str(), legacy.length());
        ramProgBytes = legacy.length();
        formatHash32(h, ramProgHash);
        if (editorOk) {
            String migErr;
            if (saveProgram(legacy, migErr)) {
                clearLegacyNvsProgram();
                note("PROG migrated NVS->FS");
                Serial.printf("Zmigrowano program z NVS do LittleFS (%u B, %s) i zwolniono NVS\n",
                              (unsigned)legacy.length(), ramProgHash);
            } else {
                savedProgBytes = legacy.length();
                strcpy(savedProgHash, ramProgHash);
                progSaved = true;
                note("PROG migrate fail; kept NVS");
                Serial.printf("UWAGA: migracja NVS->LittleFS nieudana (%s), zostawiono w NVS\n", migErr.c_str());
            }
        } else {
            savedProgBytes = legacy.length();
            strcpy(savedProgHash, ramProgHash);
            progSaved = true;
            note("PROG boot NVS (no FS)");
            Serial.printf("Program z NVS (brak LittleFS), %u B (%s)\n", (unsigned)legacy.length(), ramProgHash);
        }
        return;
    }

    loadProgramText(DEMO_JSON);
    String compact;
    serializeJson(program, compact);
    ramProgBytes = compact.length();
    formatHash32(fnv1a32((const uint8_t *)compact.c_str(), compact.length()), ramProgHash);
    savedProgBytes = 0;
    savedProgHash[0] = '\0';
    progSaved = false;
    Serial.println("Program demo: zielona kropka, przycisk Atoma -> czerwone serce");
}

bool powerHintUsbSwitchOff();

void handleStatus() {
    char volt[16];
    if (batteryVolts >= 2.0f && batteryVolts <= 5.2f) snprintf(volt, sizeof(volt), "%.2f", batteryVolts);
    else snprintf(volt, sizeof(volt), "null");
    char amps[16];
    if (inaOk) snprintf(amps, sizeof(amps), "%.3f", batteryAmps);
    else snprintf(amps, sizeof(amps), "null");
    // |I| > 30 mA: + = ładowanie, − = rozładowanie (kierunek jak M5); ~0 → null.
    const char *charge =
        !inaOk ? "null" : (batteryAmps > 0.03f ? "true" : (batteryAmps < -0.03f ? "false" : "null"));
    const char *switchHint = powerHintUsbSwitchOff() ? "\"off\"" : "null";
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
    char body[768];
    snprintf(body, sizeof(body),
             "{\"pad\":%s,\"model\":%s%s%s,\"padBattery\":%s,\"voltage\":%s,\"current\":%s,\"charging\":%s,"
             "\"switchHint\":%s,\"motion\":%s,\"imu\":%s,"
             "\"tilt\":[%.1f,%.1f,%.1f],\"ssid\":\"Atom-Studio\",\"ip\":%s%s%s,"
             "\"fsOk\":%s,\"fsTotal\":%u,\"fsFree\":%u,"
             "\"progSaved\":%s,\"progBytes\":%u,\"progHash\":%s%s%s,"
             "\"savedBytes\":%u,\"savedHash\":%s%s%s}",
             padConnected() ? "true" : "false",
             model[0] ? "\"" : "",
             model[0] ? model : "null",
             model[0] ? "\"" : "",
             padBat,
             volt,
             amps,
             charge,
             switchHint,
             motionOk ? "true" : "false",
             imuOk ? "true" : "false",
             tiltDeg[0], tiltDeg[1], tiltDeg[2],
             ip[0] ? "\"" : "",
             ip[0] ? ip : "null",
             ip[0] ? "\"" : "",
             editorOk ? "true" : "false",
             (unsigned)cachedFsTotal,
             (unsigned)cachedFsFree,
             progSaved ? "true" : "false",
             (unsigned)ramProgBytes,
             ramProgHash[0] ? "\"" : "",
             ramProgHash[0] ? ramProgHash : "null",
             ramProgHash[0] ? "\"" : "",
             (unsigned)savedProgBytes,
             savedProgHash[0] ? "\"" : "",
             savedProgHash[0] ? savedProgHash : "null",
             savedProgHash[0] ? "\"" : "");
    sendJson(200, body);
}

static String uploadRawBody;
static File uploadTmpFile;
static bool uploadStreamingToFs = false;
static bool uploadFsWriteErr = false;
static size_t uploadRawTotal = 0;
static size_t uploadRawWritten = 0;
static uint32_t uploadStreamHash = 2166136261u;
static bool uploadRawTooBig = false;
static bool uploadRawAllocFail = false;
static bool uploadRawAborted = false;

void handleUploadRaw() {
    HTTPRaw &raw = server.raw();
    if (raw.status == RAW_START) {
        if (uploadTmpFile) uploadTmpFile.close();
        uploadRawBody = String();
        uploadStreamingToFs = false;
        uploadFsWriteErr = false;
        uploadRawTotal = 0;
        uploadRawWritten = 0;
        uploadStreamHash = 2166136261u;
        uploadRawTooBig = false;
        uploadRawAllocFail = false;
        uploadRawAborted = false;

        int cl = server.clientContentLength();
        if (cl > (int)MAX_PROGRAM_BYTES) {
            uploadRawTooBig = true;
            return;
        }
        if (editorOk && cl > 0) {
            updateFsStats();
            if (cachedFsFree >= (size_t)cl + MIN_FS_MARGIN_BYTES) {
                if (LittleFS.exists(PROGRAM_TMP_PATH)) {
                    LittleFS.remove(PROGRAM_TMP_PATH);
                }
                uploadTmpFile = LittleFS.open(PROGRAM_TMP_PATH, "w");
                if (uploadTmpFile) {
                    uploadStreamingToFs = true;
                    return;
                }
            }
        }
        if (cl > 0) {
            if (!uploadRawBody.reserve((size_t)cl + 1)) {
                uploadRawAllocFail = true;
            }
        }
    } else if (raw.status == RAW_WRITE) {
        uploadRawTotal += raw.currentSize;
        if (uploadRawTotal > MAX_PROGRAM_BYTES) {
            uploadRawTooBig = true;
            uploadRawBody = String();
            if (uploadTmpFile) {
                uploadTmpFile.close();
                LittleFS.remove(PROGRAM_TMP_PATH);
            }
            uploadStreamingToFs = false;
            return;
        }
        if (uploadStreamingToFs) {
            if (!uploadFsWriteErr && raw.currentSize > 0) {
                for (size_t i = 0; i < raw.currentSize; i++) {
                    uploadStreamHash ^= raw.buf[i];
                    uploadStreamHash *= 16777619u;
                }
                size_t w = uploadTmpFile.write(raw.buf, raw.currentSize);
                uploadRawWritten += w;
                if (w != raw.currentSize) {
                    uploadFsWriteErr = true;
                    uploadTmpFile.close();
                    LittleFS.remove(PROGRAM_TMP_PATH);
                }
            }
            return;
        }
        if (!uploadRawTooBig && !uploadRawAllocFail && raw.currentSize > 0) {
            if (!uploadRawBody.concat(raw.buf, (unsigned int)raw.currentSize)) {
                uploadRawAllocFail = true;
                uploadRawBody = String();
            }
        }
    } else if (raw.status == RAW_END) {
        if (uploadTmpFile) {
            uploadTmpFile.flush();
            uploadTmpFile.close();
        }
    } else if (raw.status == RAW_ABORTED) {
        if (uploadTmpFile) {
            uploadTmpFile.close();
            LittleFS.remove(PROGRAM_TMP_PATH);
        }
        uploadStreamingToFs = false;
        uploadRawAborted = true;
        uploadRawBody = String();
    }
}

void handleUpload() {
    if (uploadTmpFile) {
        uploadTmpFile.flush();
        uploadTmpFile.close();
    }
    if (uploadRawAborted) {
        uploadRawBody = String();
        if (uploadStreamingToFs) LittleFS.remove(PROGRAM_TMP_PATH);
        uploadStreamingToFs = false;
        sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"aborted\"}");
        return;
    }
    if (uploadRawTooBig) {
        uploadRawBody = String();
        if (uploadStreamingToFs) LittleFS.remove(PROGRAM_TMP_PATH);
        uploadStreamingToFs = false;
        char resp[144];
        snprintf(resp, sizeof(resp),
                 "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                 (unsigned)uploadRawTotal, (unsigned)MAX_PROGRAM_BYTES);
        sendJson(413, resp);
        return;
    }

    if (uploadStreamingToFs) {
        uploadStreamingToFs = false;
        if (uploadRawTotal == 0) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"empty\"}");
            return;
        }
        if (uploadFsWriteErr || uploadRawWritten != uploadRawTotal) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            updateFsStats();
            const char *errCode = (cachedFsFree < uploadRawTotal + MIN_FS_MARGIN_BYTES) ? "no_space" : "tmp_write_incomplete";
            int st = (!strcmp(errCode, "no_space")) ? 507 : 500;
            char resp[192];
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"%s\",\"bytes\":%u,\"fsFree\":%u}",
                     errCode, (unsigned)uploadRawTotal, (unsigned)cachedFsFree);
            sendJson(st, resp);
            return;
        }

        // Krok A: Weryfikacja rozmiaru, hasha i flagi IMU z /program.tmp przez okno na stosie.
        File check = LittleFS.open(PROGRAM_TMP_PATH, "r");
        if (!check || check.size() != uploadRawTotal) {
            if (check) check.close();
            LittleFS.remove(PROGRAM_TMP_PATH);
            sendJson(500, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"tmp_verify_size\"}");
            return;
        }
        uint8_t buf[256];
        char window[256 + 8];
        size_t overlap = 0;
        size_t totalRead = 0;
        uint32_t readHash = 2166136261u;
        bool nextUsesImu = false;
        while (totalRead < uploadRawTotal) {
            size_t chunk = uploadRawTotal - totalRead;
            if (chunk > sizeof(buf)) chunk = sizeof(buf);
            size_t got = check.read(buf, chunk);
            if (got == 0) break;
            for (size_t i = 0; i < got; i++) {
                readHash ^= buf[i];
                readHash *= 16777619u;
            }
            memcpy(window + overlap, buf, got);
            window[overlap + got] = '\0';
            if (!nextUsesImu && (strstr(window, "\"tilt\"") || strstr(window, "\"gyro\""))) {
                nextUsesImu = true;
            }
            size_t combined = overlap + got;
            overlap = combined >= 7 ? 7 : combined;
            memmove(window, window + combined - overlap, overlap);
            totalRead += got;
        }
        check.close();
        if (totalRead != uploadRawTotal || readHash != uploadStreamHash) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            sendJson(500, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"tmp_verify_hash\"}");
            return;
        }

        // Krok B: Zwolnij stary AST przed parsowaniem z pliku, z pełnym rollbackiem w razie błędu.
        program.clear();
        File jf = LittleFS.open(PROGRAM_TMP_PATH, "r");
        DeserializationError err = jf ? deserializeJson(program, jf) : DeserializationError::InvalidInput;
        if (jf) jf.close();
        if (err || !program["loops"].is<JsonArray>()) {
            Serial.printf("JSON odrzucony: %s\n", err.c_str());
            LittleFS.remove(PROGRAM_TMP_PATH);
            restorePreviousProgram();
            if (err == DeserializationError::NoMemory) {
                char resp[144];
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                         (unsigned)uploadRawTotal, (unsigned)MAX_PROGRAM_BYTES);
                sendJson(413, resp);
            } else {
                sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"json\"}");
            }
            return;
        }

        // Krok C: Aktywacja programu w RAM i atomowa podmiana /program.tmp -> /program.json.
        memset(vars, 0, sizeof(vars));
        resetServoCache();
        stopMotors();
        programUsesImu = nextUsesImu;
        ramProgBytes = uploadRawTotal;
        formatHash32(uploadStreamHash, ramProgHash);

        bool renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
        if (!renamed && LittleFS.exists(PROGRAM_PATH)) {
            LittleFS.remove(PROGRAM_PATH);
            renamed = LittleFS.rename(PROGRAM_TMP_PATH, PROGRAM_PATH);
        }
        bool finalOk = false;
        if (renamed) {
            File fin = LittleFS.open(PROGRAM_PATH, "r");
            if (fin && fin.size() == uploadRawTotal) finalOk = true;
            if (fin) fin.close();
        } else {
            LittleFS.remove(PROGRAM_TMP_PATH);
        }

        char msg[64];
        char resp[256];
        if (finalOk) {
            savedProgBytes = uploadRawTotal;
            strcpy(savedProgHash, ramProgHash);
            progSaved = true;
            updateFsStats();
            snprintf(msg, sizeof(msg), "UPLOAD ok %uB %s", (unsigned)ramProgBytes, ramProgHash);
            note(msg);
            Serial.printf("Program wgrany i zapisany, %u B (%s)\n", (unsigned)ramProgBytes, ramProgHash);
            snprintf(resp, sizeof(resp),
                     "{\"ok\":true,\"runningInRam\":true,\"saved\":true,\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
                     (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
            sendJson(200, resp);
            return;
        }

        progSaved = false;
        updateFsStats();
        snprintf(msg, sizeof(msg), "UPLOAD ERR rename_failed %uB", (unsigned)ramProgBytes);
        note(msg);
        Serial.printf("BLAD zapisu programu (%u B, %s): rename_failed\n",
                      (unsigned)ramProgBytes, ramProgHash);
        snprintf(resp, sizeof(resp),
                 "{\"ok\":false,\"runningInRam\":true,\"saved\":false,\"error\":\"rename_failed\",\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
                 (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
        sendJson(500, resp);
        return;
    }

    if (uploadRawAllocFail) {
        uploadRawBody = String();
        sendJson(507, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"ram_full\"}");
        return;
    }

    String body = std::move(uploadRawBody);
    uploadRawBody = String();
    if (body.length() == 0 && uploadRawTotal == 0 && server.hasArg("plain")) {
        body = server.arg("plain");
    }
    if (body.length() == 0) {
        sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"empty\"}");
        return;
    }
    if (body.length() > MAX_PROGRAM_BYTES) {
        char resp[144];
        snprintf(resp, sizeof(resp),
                 "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                 (unsigned)body.length(), (unsigned)MAX_PROGRAM_BYTES);
        sendJson(413, resp);
        return;
    }
    bool noMem = false;
    if (!loadProgramText(body.c_str(), &noMem)) {
        if (noMem) {
            char resp[144];
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                     (unsigned)body.length(), (unsigned)MAX_PROGRAM_BYTES);
            sendJson(413, resp);
        } else {
            sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"json\"}");
        }
        return;
    }

    ramProgBytes = body.length();
    formatHash32(fnv1a32((const uint8_t *)body.c_str(), body.length()), ramProgHash);

    String saveErr;
    bool saved = saveProgram(body, saveErr);
    char msg[64];
    char resp[256];
    if (saved) {
        snprintf(msg, sizeof(msg), "UPLOAD ok %uB %s", (unsigned)ramProgBytes, ramProgHash);
        note(msg);
        Serial.printf("Program wgrany i zapisany, %u B (%s)\n", (unsigned)ramProgBytes, ramProgHash);
        snprintf(resp, sizeof(resp),
                 "{\"ok\":true,\"runningInRam\":true,\"saved\":true,\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
                 (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
        sendJson(200, resp);
        return;
    }

    progSaved = (savedProgHash[0] != '\0' && savedProgBytes == ramProgBytes && strcmp(savedProgHash, ramProgHash) == 0);
    snprintf(msg, sizeof(msg), "UPLOAD ERR %s %uB", saveErr.c_str(), (unsigned)ramProgBytes);
    note(msg);
    Serial.printf("BLAD zapisu programu (%u B, %s): %s\n",
                  (unsigned)ramProgBytes, ramProgHash, saveErr.c_str());
    int status = (saveErr == "no_space" || saveErr == "nvs_no_space" || saveErr == "littlefs_unavailable_too_big_for_nvs")
                     ? 507
                     : 500;
    snprintf(resp, sizeof(resp),
             "{\"ok\":false,\"runningInRam\":true,\"saved\":false,\"error\":\"%s\",\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
             saveErr.c_str(), (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
    sendJson(status, resp);
}

void handleProgram() {
    String body;
    if (progSaved && editorOk && LittleFS.exists(PROGRAM_PATH) && readFileToString(PROGRAM_PATH, body)) {
        sendJson(200, body);
        return;
    }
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

void handleBtForget() {
    forgetBtRequested = true;
    BP32.enableNewBluetoothConnections(true);
    note("BT forget");
    sendJson(200, "{\"ok\":true}");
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

bool inaRead16(uint8_t reg, uint16_t *out) {
    Wire.beginTransmission(INA_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission() != 0) return false;
    if (Wire.requestFrom(INA_ADDR, (uint8_t)2) != 2) return false;
    *out = ((uint16_t)Wire.read() << 8) | Wire.read();
    return true;
}

void readBattery() {
    if (!inaOk) return;
    uint16_t busRaw = 0;
    if (!inaRead16(0x02, &busRaw)) return;
    batteryVolts = busRaw * 0.00125f;
    // Surowy shunt (LSB 2.5 µV), R = 0.02 Ω jak w M5AtomicMotion::calibrate(0.02, …).
    uint16_t shuntRaw = 0;
    if (!inaRead16(0x01, &shuntRaw)) return;
    float vShunt = (int16_t)shuntRaw * 0.0000025f;
    // Na Motion Base kierunek bocznika jest odwrotny do „+ = charge” z notatek M5.
    batteryAmps = -(vShunt / 0.02f);
}

// USB zasila Atom, a INA widzi szynę ~4.21 V bez prądu ładowania —
// typowe przy przełączniku bazy OFF (ogniwo odcięte, cut-off ładowania to 4.14 V).
bool powerHintUsbSwitchOff() {
    return inaOk && batteryVolts >= 4.20f && fabsf(batteryAmps) < 0.08f;
}

void drawUsbSwitchOffHint() {
    // Statyczny czerwony X — USB jest, baza OFF (nie ładuje).
    matrix.clear();
    uint32_t c = matrix.Color(220, 0, 0);
    static const uint8_t px[] = {
        1, 0, 0, 0, 1,
        0, 1, 0, 1, 0,
        0, 0, 1, 0, 0,
        0, 1, 0, 1, 0,
        1, 0, 0, 0, 1
    };
    for (int i = 0; i < NUM_LEDS; i++) {
        if (px[i]) matrix.setPixelColor(i, c);
    }
    matrix.show();
    matrixDirty = false;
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
    atomPressed = down && !forgot;
}

void onConnectedController(ControllerPtr ctl) {
    if (myController != nullptr) return;
    myController = ctl;
    ctl->setPlayerLEDs(0x01);
    padConnectedAt = millis();
    padSawData = false;
    // Skanowanie w trakcie gry zjada radio i zrywa tryb D.
    BP32.enableNewBluetoothConnections(false);
    // Wi-Fi zostaje (STA + mDNS + HTTP) — bez odcinania przy padzie.
    char line[56];
    snprintf(line, sizeof(line), "PAD on %s", ctl->getModelName().c_str());
    pushBtNote(line);
}

void onDisconnectedController(ControllerPtr ctl) {
    if (myController != ctl) return;
    unsigned long dur = padConnectedAt ? (millis() - padConnectedAt) / 1000 : 0;
    myController = nullptr;
    stopMotorsRequested = true;
    char line[56];
    snprintf(line, sizeof(line), "PAD off po %lus data=%d", dur, padSawData ? 1 : 0);
    padSawData = false;
    pushBtNote(line);
    BP32.enableNewBluetoothConnections(true);
}

void btTask(void *) {
    for (;;) {
        if (forgetBtRequested && padLock &&
            xSemaphoreTake(padLock, pdMS_TO_TICKS(5)) == pdTRUE) {
            forgetBtRequested = false;
            BP32.forgetBluetoothKeys();
            BP32.enableNewBluetoothConnections(true);
            xSemaphoreGive(padLock);
        }
        // update() bez locka — wcześniej trzymanie mutexa w trakcie update blokowało główny loop.
        BP32.update();
        if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(2)) == pdTRUE) {
            snapshotPadFromController();
            if (myController && myController->isConnected() && myController->hasData()) {
                padSawData = true;
            }
            xSemaphoreGive(padLock);
        }
        vTaskDelay(pdMS_TO_TICKS(1));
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
    // 400 kHz — Atomic Motion / typowy M5; 100 kHz wydłużało każdy zapis servo/motor.
    Wire.setClock(400000);
    delay(20);
    scanI2c();
    motionOk = i2cPresent(MOTION_ADDR);
    inaOk = i2cPresent(INA_ADDR);
    imuOk = initImu();
    Serial.printf("Baza ruchu (0x38): %s, bateria (0x40): %s, IMU: %s\n",
                  motionOk ? "tak" : "brak",
                  inaOk ? "tak" : "brak",
                  imuOk ? "tak" : "brak");
    if (inaOk) {
        // Config jak M5: avg16, conv 1.1 ms, continuous shunt+bus.
        Wire.beginTransmission(INA_ADDR);
        Wire.write(0x00);
        Wire.write(0x41);
        Wire.write(0x27);
        Wire.endTransmission();
        // Kalibracja prądu: Rshunt 0.02 Ω, iMax 8.192 A (M5AtomicMotion).
        // CAL = 0.00512 / (currentLSB * R) przy currentLSB ≈ 0.0001 → 2560.
        Wire.beginTransmission(INA_ADDR);
        Wire.write(0x05);
        Wire.write(0x0A);
        Wire.write(0x00);
        Wire.endTransmission();
    }
    stopMotors();

    BP32.setup(&onConnectedController, &onDisconnectedController);

    // Domowe Wi-Fi bez SoftAP (AP+STA+BT = wolniejsze raporty gałki).
    // Bez zapisanych sieci: tylko AP Atom-Studio.
    // Na tym IDF sleep MUSI być true przy WiFi+BT — inaczej abort() i boot-loop.
    // MIN_MODEM = lżejszy sleep niż domyślny MAX (mniej falującego lagu BT).
    WiFi.setSleep(true);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    esp_coex_preference_set(ESP_COEX_PREFER_BT);
    WiFi.setAutoReconnect(false);
    WiFi.setHostname("atom");
    if (WIFI_NETWORK_COUNT) {
        WiFi.mode(WIFI_STA);
        WiFi.begin(WIFI_NETWORKS[0].ssid, WIFI_NETWORKS[0].pass);
        Serial.printf("Lacze z %s...\n", WIFI_NETWORKS[0].ssid);
    } else {
        WiFi.mode(WIFI_AP);
        WiFi.softAP(AP_SSID);
        Serial.printf("Wi-Fi %s  http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
    }
    if (MDNS.begin("atom")) {
        MDNS.addService("http", "tcp", 80);
        Serial.println("mDNS: http://atom.local");
    }
    BP32.enableNewBluetoothConnections(true);

    editorOk = LittleFS.begin(false);
    updateFsStats();
    Serial.println(editorOk ? "Edytor jest w pamieci Atoma" : "Brak edytora w pamieci Atoma");
    loadLog();
    dumpLog();
    note("START");

    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/status", HTTP_OPTIONS, handleOptions);
    server.on("/api/upload", HTTP_POST, handleUpload, handleUploadRaw);
    server.on("/api/upload", HTTP_OPTIONS, handleOptions);
    server.on("/api/program", HTTP_GET, handleProgram);
    server.on("/api/program", HTTP_OPTIONS, handleOptions);
    server.on("/api/log", HTTP_GET, handleLog);
    server.on("/api/log", HTTP_OPTIONS, handleOptions);
    server.on("/api/btforget", HTTP_POST, handleBtForget);
    server.on("/api/btforget", HTTP_GET, handleBtForget);
    server.on("/api/btforget", HTTP_OPTIONS, handleOptions);
    server.on("/", HTTP_GET, handleEditorRoot);
    if (editorOk) server.serveStatic("/", LittleFS, "/");
    server.begin();

    loadStoredOrDemo();
    padLock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(btTask, "bt", 8192, nullptr, 5, nullptr, 1);
    Serial.println("Szukam pada 8BitDo (tryb S lub D, przycisk parowania 3 s)");
}

void serviceHomeWifi() {
    if (!WIFI_NETWORK_COUNT) return;
    static bool announced = false;
    static unsigned long lastTry = 0;
    if (WiFi.status() == WL_CONNECTED) {
        if (!announced) {
            announced = true;
            char line[48];
            snprintf(line, sizeof(line), "WIFI on %s", WiFi.localIP().toString().c_str());
            note(line);
            Serial.printf("Domowe Wi-Fi (%s): http://%s/\n",
                          WIFI_NETWORKS[homeNetIndex].ssid, WiFi.localIP().toString().c_str());
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
            MDNS.end();
            if (MDNS.begin("atom")) {
                MDNS.addService("http", "tcp", 80);
                Serial.println("mDNS: http://atom.local");
            }
        }
        return;
    }
    if (announced) {
        announced = false;
        note("WIFI off");
        Serial.println("Domowe Wi-Fi zerwane");
    }
    unsigned long now = millis();
    if (now - lastTry < 15000) return;
    lastTry = now;
    Serial.printf("WiFi status=%d, nastepna siec...\n", (int)WiFi.status());
    homeNetIndex = (homeNetIndex + 1) % WIFI_NETWORK_COUNT;
    // Bez delay() — blokowałby serwo/BT na czas reconnectu.
    WiFi.disconnect(false);
    WiFi.begin(WIFI_NETWORKS[homeNetIndex].ssid, WIFI_NETWORKS[homeNetIndex].pass);
    Serial.printf("Lacze z %s...\n", WIFI_NETWORKS[homeNetIndex].ssid);
}

void loop() {
    unsigned long now = millis();
    // HTTP zawsze — Wi-Fi nie jest odcinane przy padzie (co najwyżej rzadziej).
    static unsigned long lastHttp = 0;
    unsigned long httpEvery = padSnap.connected ? 50 : 20;
    if (now - lastHttp >= httpEvery) {
        lastHttp = now;
        server.handleClient();
    }
    if (stopMotorsRequested) {
        stopMotorsRequested = false;
        stopMotors();
    }
    drainBtNotes();
    pollPadButtons();
    pollButton();
    serviceHomeWifi();

    static unsigned long lastTick = 0;
    static unsigned long lastProgramUs = 0;
    static unsigned long lastVolt = 0;
    static unsigned long lastLog = 0;
    static bool showingUsbOffX = false;

    // Z padem: pętla programu co 5 ms, bez pada: 10 ms.
    unsigned long frameMs = padSnap.connected ? 5 : 10;
    if (now - lastTick >= frameMs) {
        lastTick = now;
        if (programUsesImu) pollImu();
        // Hint USB+OFF tylko bez pada (matrix.show psuje BT).
        if (now >= matrixHoldUntil) {
            bool hint = !padSnap.connected && powerHintUsbSwitchOff();
            if (hint) {
                if (!showingUsbOffX) {
                    drawUsbSwitchOffHint();
                    showingUsbOffX = true;
                }
            } else {
                if (showingUsbOffX) {
                    // Zejście z OFF→ON: zgaś X i od razu normalny program.
                    showingUsbOffX = false;
                    matrix.clear();
                    matrix.show();
                    matrixDirty = true;
                }
                unsigned long us = micros();
                if (lastProgramUs) {
                    float dt = (us - lastProgramUs) * 1e-6f;
                    loopTickSec = (dt > 0.0f && dt < 1.0f) ? dt : 0.01f;
                } else {
                    loopTickSec = 0.01f;
                }
                lastProgramUs = us;
                runProgram();
            }
        }
    }
    // Przy X (podejrzenie OFF) mierz częściej — po ON szybko zejdzie z hintu.
    unsigned long voltEvery = padSnap.connected ? 5000 : (showingUsbOffX ? 200 : 1000);
    if (now - lastVolt >= voltEvery) {
        lastVolt = now;
        readBattery();
    }
    if (now - lastLog >= 3000) {
        lastLog = now;
        // Przy padzie nie zapisuj LittleFS — ring w RAM wystarczy do /api/log.
        if (!padSnap.connected) saveLog();
        // Serial przy padzie też pomijamy — UART potrafi przyciąć pętlę.
        if (padSnap.connected) return;
        bool saw = false;
        if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(8)) == pdTRUE) {
            saw = padSawData;
            padSawData = false;
            xSemaphoreGive(padLock);
        }
        int glitches = 0;
        for (int i = 0; i < BTN_COUNT; i++) glitches += btnGlitchN[i];
        Serial.printf("pad=%d model=%s data=%d lx=%d ly=%d A=%d bat=%d M1=%d sv=%d glitch=%d "
                      "tilt=%.1f,%.1f gyroY=%.1f wifi=%s\n",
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
                      tiltDeg[0], tiltDeg[1], gyroDps[1],
                      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "szukam");
    }
}
