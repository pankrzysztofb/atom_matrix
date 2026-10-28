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
#include "demo_program.h"
#include "runtime.h"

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

Adafruit_NeoPixel matrix(NUM_LEDS, MATRIX_PIN, NEO_GRB + NEO_KHZ800);
ControllerPtr myController = nullptr;
WebServer server(80);
Preferences prefs;
ProgramRuntime robot;

bool editorOk = false;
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
size_t homeNetIndex = 0;
float batteryVolts = -1;
float batteryAmps = 0;  // INA226: po korekcie znaku + = ładowanie (Rshunt 0.02 Ω)
unsigned long matrixHoldUntil = 0;

// Ostatnie zdarzenia sesji. Po resecie (wtyczka USB) lecą na Serial,
// a na żywo są pod http://atom.local/api/log
static const int LOG_LINES = 120;
static const int LOG_LEN = 80;
static char logRing[LOG_LINES][LOG_LEN];
static int logNext = 0;
static int logFilled = 0;
static bool logDirty = false;

static const int BTN_COUNT = RUNTIME_BUTTONS;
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

void writeMotion(uint8_t reg, uint8_t value) {
    if (!motionOk) return;
    Wire.beginTransmission(MOTION_ADDR);
    Wire.write(reg);
    Wire.write(value);
    Wire.endTransmission();
}

void hwWriteMotion(void *, uint8_t reg, uint8_t value) {
    writeMotion(reg, value);
    if (reg > 3) return;
    char line[32];
    snprintf(line, sizeof(line), "SERVO %d %d", reg + 1, value);
    // Do ringa (/api/log) każda zmiana; Serial pomijamy — przy gałce 200 Hz
    // println blokowałby pętlę i dawał „czasem lag”.
    noteToRing(line, false);
}

void hwClearMatrix(void *) {
    matrix.clear();
}

void hwSetPixel(void *, int index, uint8_t r, uint8_t g, uint8_t b) {
    matrix.setPixelColor(index, matrix.Color(r, g, b));
}

RuntimeHooks motionHooks() {
    RuntimeHooks hooks;
    hooks.writeMotion = hwWriteMotion;
    hooks.clearMatrix = hwClearMatrix;
    hooks.setPixel = hwSetPixel;
    hooks.ctx = nullptr;
    return hooks;
}

void stopMotors() {
    runtimeStopMotors(robot, motionHooks());
}

bool padConnected() {
    return padSnap.connected;
}

void flushMatrixShow() {
    // NeoPixel show() blokuje przerwania — bez pada od razu; z padem max co ~80 ms,
    // żeby przycisk pada nadal zmieniał matrycę, a BT nie dostawał show co 5 ms.
    if (!robot.matrixDirty) return;
    static unsigned long lastMatrixShow = 0;
    unsigned long t = millis();
    if (padSnap.connected && t - lastMatrixShow < 80) return;
    matrix.show();
    robot.matrixDirty = false;
    lastMatrixShow = t;
}

void runProgram() {
    RobotInput in{};
    in.padConnected = padSnap.connected;
    for (int i = 0; i < 4; i++) in.axis[i] = padSnap.axis[i];
    for (int i = 0; i < BTN_COUNT; i++) in.button[i] = btnStable[i];
    in.atomPressed = atomPressed;
    in.imuOk = imuOk;
    for (int i = 0; i < 3; i++) {
        in.tilt[i] = tiltDeg[i];
        in.gyro[i] = gyroDps[i];
    }
    in.tickSec = loopTickSec;
    runtimeRunFrame(robot, in, motionHooks());
    flushMatrixShow();
}

bool loadProgramText(const char *text) {
    const char *err = nullptr;
    if (!runtimeLoad(robot, text, motionHooks(), &err)) {
        Serial.printf("JSON odrzucony: %s\n", err ? err : "");
        return false;
    }
    return true;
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
    PadRaw raw{};
    raw.a = myController->a();
    raw.b = myController->b();
    raw.x = myController->x();
    raw.y = myController->y();
    raw.l1 = myController->l1();
    raw.r1 = myController->r1();
    raw.l2 = myController->l2();
    raw.r2 = myController->r2();
    raw.up = dpad & DPAD_UP;
    raw.down = dpad & DPAD_DOWN;
    raw.left = dpad & DPAD_LEFT;
    raw.right = dpad & DPAD_RIGHT;
    runtimeShellButtons(nintendo, raw, padSnap.rawBtn);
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
                snprintf(line, sizeof(line), "BTN %s up", runtimeButtonName(i));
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
                         runtimeButtonName(i), (unsigned)btnGlitchN[i], held);
                note(line);
                btnGlitchN[i] = 0;
                btnGlitchLogAt[i] = now;
            }
        }
        btnLastRaw[i] = raw;
        btnChangeAt[i] = now;
        btnStable[i] = raw;
        char line[40];
        snprintf(line, sizeof(line), "BTN %s %s", runtimeButtonName(i), raw ? "down" : "up");
        note(line);
    }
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
    Serial.println("Program demo: zielona kropka, przycisk Atoma -> czerwone serce");
}

void saveProgram(const String &body) {
    prefs.begin("atom", false);
    prefs.putString("prog", body);
    prefs.end();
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
    char body[480];
    snprintf(body, sizeof(body),
             "{\"pad\":%s,\"model\":%s%s%s,\"padBattery\":%s,\"voltage\":%s,\"current\":%s,\"charging\":%s,"
             "\"switchHint\":%s,\"motion\":%s,\"imu\":%s,"
             "\"tilt\":[%.1f,%.1f,%.1f],\"ssid\":\"Atom-Studio\",\"ip\":%s%s%s}",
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
    serializeJson(robot.program, body);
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
    robot.matrixDirty = false;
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
        if (robot.programUsesImu) pollImu();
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
                    robot.matrixDirty = true;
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
                      robot.lastMotorLog[0],
                      robot.sentServo[0] < 0 ? -1 : robot.sentServo[0],
                      glitches,
                      tiltDeg[0], tiltDeg[1], gyroDps[1],
                      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "szukam");
    }
}
