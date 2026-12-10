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
#include "esp_system.h"
#include "esp_wifi.h"
#include <freertos/semphr.h>
#include <stdarg.h>
#include <sys/select.h>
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
WiFiServer liveServer(81);
WiFiClient liveClient;
Preferences prefs;
ProgramRuntime robot;

static const char *PROGRAM_PATH = "/program.json";
static const char *PROGRAM_TMP_PATH = "/program.tmp";
static const char *PADMAPS_PATH = "/padmaps.json";
static const char *PADMAPS_TMP_PATH = "/padmaps.tmp";
static const size_t MAX_PROGRAM_BYTES = 12000;
static const size_t MAX_NVS_FALLBACK_BYTES = 3800;
static const size_t MIN_FS_MARGIN_BYTES = 8192;
static const int MAX_PAD_MAPS = 16;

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
size_t homeNetIndex = 0;
float batteryVolts = -1;
float batteryAmps = 0;  // INA226: po korekcie znaku + = ładowanie (Rshunt 0.02 Ω)
unsigned long matrixHoldUntil = 0;
bool showingUsbOffX = false;
uint16_t liveBtnLatch = 0;
bool liveAtomLatch = false;
bool liveWantsImu = false;
unsigned long livePollImuUntil = 0;
unsigned long liveLastSendMs = 0;
unsigned long liveBlockedSinceMs = 0;
uint32_t liveLastHash = 0;

// Dwa oddzielne pierścienie logów:
// - sysRing: zdarzenia krytyczne i systemowe (zapisywane atomowo do /session.log)
// - teleRing: wysokoczęstotliwościowa telemetria wejść/wyjść (tylko w RAM)
static const int SYS_LOG_LINES = 80;
static const int SYS_LOG_LEN = 96;
static char sysRing[SYS_LOG_LINES][SYS_LOG_LEN];
static int sysNext = 0;
static int sysFilled = 0;
static bool sysLogDirty = false;
static unsigned long sysDirtySince = 0;

static const int TELE_LOG_LINES = 60;
static const int TELE_LOG_LEN = 64;
static char teleRing[TELE_LOG_LINES][TELE_LOG_LEN];
static int teleNext = 0;
static int teleFilled = 0;

static uint32_t bootCount = 0;
static unsigned long lastMotionActivityMs = 0;
static size_t cachedNvsFree = 0;
static unsigned long lastSaveLogFailMs = 0;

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
    char mac[18];
};
PadSnap padSnap;

struct PadMapEntry {
    char mac[18];
    uint8_t map[BTN_COUNT];
};
PadMapEntry padMaps[MAX_PAD_MAPS];
int padMapCount = 0;
uint8_t activePadMap[BTN_COUNT] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
char activePadMac[18] = "";

bool btnStable[BTN_COUNT];
bool btnLastRaw[BTN_COUNT];
unsigned long btnChangeAt[BTN_COUNT];
uint16_t btnGlitchN[BTN_COUNT];
unsigned long btnGlitchLogAt[BTN_COUNT];

void noteSys(const char *msg, bool flushNow = false);
void noteSysf(bool flushNow, const char *fmt, ...);
void noteTele(const char *msg, bool toSerial);
void logNote(const char *msg);
void saveLog();
void updateFsStats();

const char *resetReasonName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON: return "POWERON";
        case ESP_RST_EXT: return "EXT";
        case ESP_RST_SW: return "SW";
        case ESP_RST_PANIC: return "PANIC";
        case ESP_RST_INT_WDT: return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT: return "WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_SDIO: return "SDIO";
        default: return "UNKNOWN";
    }
}

void noteSys(const char *msg, bool flushNow) {
    snprintf(sysRing[sysNext], SYS_LOG_LEN, "#%lu %lu %s",
             (unsigned long)bootCount, millis(), msg ? msg : "");
    // Przy padzie zero UART — USB-Serial + monitor z Maca potrafią zjeść timing BT.
    if (!padSnap.connected) Serial.println(sysRing[sysNext]);
    sysNext = (sysNext + 1) % SYS_LOG_LINES;
    if (sysFilled < SYS_LOG_LINES) sysFilled++;
    if (!sysLogDirty) {
        sysLogDirty = true;
        sysDirtySince = millis();
    }
    if (flushNow) saveLog();
}

void noteSysf(bool flushNow, const char *fmt, ...) {
    char buf[SYS_LOG_LEN];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    noteSys(buf, flushNow);
}

void noteTele(const char *msg, bool toSerial) {
    snprintf(teleRing[teleNext], TELE_LOG_LEN, "#%lu %lu %s",
             (unsigned long)bootCount, millis(), msg ? msg : "");
    if (toSerial) Serial.println(teleRing[teleNext]);
    teleNext = (teleNext + 1) % TELE_LOG_LINES;
    if (teleFilled < TELE_LOG_LINES) teleFilled++;
}

void logNote(const char *msg) {
    noteSys(msg, false);
}

void saveLog() {
    if (!sysLogDirty || !editorOk) return;
    File file = LittleFS.open("/session.log.tmp", "w");
    if (!file) {
        lastSaveLogFailMs = millis();
        return;
    }
    int start = (sysFilled == SYS_LOG_LINES) ? sysNext : 0;
    bool writeOk = true;
    for (int i = 0; i < sysFilled; i++) {
        if (file.println(sysRing[(start + i) % SYS_LOG_LINES]) == 0) {
            writeOk = false;
            break;
        }
    }
    file.close();
    if (!writeOk) {
        LittleFS.remove("/session.log.tmp");
        lastSaveLogFailMs = millis();
        return;
    }
    if (LittleFS.exists("/session.log")) LittleFS.remove("/session.log");
    if (!LittleFS.rename("/session.log.tmp", "/session.log")) {
        lastSaveLogFailMs = millis();
        return;
    }
    sysLogDirty = false;
    sysDirtySince = 0;
    lastSaveLogFailMs = 0;
    updateFsStats();
}

void loadLog() {
    if (!editorOk) return;
    if (!LittleFS.exists("/session.log") && LittleFS.exists("/session.log.tmp")) {
        LittleFS.rename("/session.log.tmp", "/session.log");
    }
    File file = LittleFS.open("/session.log", "r");
    if (!file) return;
    while (file.available()) {
        String line = file.readStringUntil('\n');
        line.trim();
        if (!line.length() || line.startsWith("===")) continue;
        strncpy(sysRing[sysNext], line.c_str(), SYS_LOG_LEN - 1);
        sysRing[sysNext][SYS_LOG_LEN - 1] = '\0';
        sysNext = (sysNext + 1) % SYS_LOG_LINES;
        if (sysFilled < SYS_LOG_LINES) sysFilled++;
    }
    file.close();
    sysLogDirty = false;
    sysDirtySince = 0;
}

void dumpLog() {
    Serial.println("--- log systemowy (ostatnie) ---");
    const int show = sysFilled < 40 ? sysFilled : 40;
    int start = (sysFilled == SYS_LOG_LINES) ? sysNext : 0;
    start = (start + (sysFilled - show) + SYS_LOG_LINES) % SYS_LOG_LINES;
    for (int i = 0; i < show; i++) Serial.println(sysRing[(start + i) % SYS_LOG_LINES]);
    Serial.println("---");
}

String logText() {
    String body;
    body.reserve((size_t)sysFilled * (SYS_LOG_LEN + 1) +
                 (size_t)teleFilled * (TELE_LOG_LEN + 1) + 96);
    body += "=== SYSTEM (/session.log) ===\n";
    if (!sysFilled) {
        body += "(pusty)\n";
    } else {
        int start = (sysFilled == SYS_LOG_LINES) ? sysNext : 0;
        for (int i = 0; i < sysFilled; i++) {
            body += sysRing[(start + i) % SYS_LOG_LINES];
            body += '\n';
        }
    }
    body += "=== TELEMETRIA (RAM) ===\n";
    if (!teleFilled) {
        body += "(brak)\n";
    } else {
        int start = (teleFilled == TELE_LOG_LINES) ? teleNext : 0;
        for (int i = 0; i < teleFilled; i++) {
            body += teleRing[(start + i) % TELE_LOG_LINES];
            body += '\n';
        }
    }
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
    // I2C od razu przy każdej zmianie — bez żadnego throttle.
    writeMotion(reg, value);
    unsigned long now = millis();
    if (reg >= 0x20) {
        if (value != 0) lastMotionActivityMs = now;
        return;
    }
    if (reg > 3) return;
    lastMotionActivityMs = now;
    static int lastLoggedServo[4] = {-999, -999, -999, -999};
    static unsigned long lastServoLogMs[4] = {0, 0, 0, 0};
    int angle = (int)value;
    int delta = abs(angle - lastLoggedServo[reg]);
    if (lastLoggedServo[reg] < 0 || delta >= 5 || (now - lastServoLogMs[reg] >= 40)) {
        lastLoggedServo[reg] = angle;
        lastServoLogMs[reg] = now;
        char line[32];
        snprintf(line, sizeof(line), "SERVO %d %d", reg + 1, angle);
        // Wysokoczęstotliwościowa telemetria tylko do teleRing (RAM) — nigdy nie nadpisuje sysRing!
        noteTele(line, false);
    }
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

bool loadProgramText(const char *text, bool *outNoMemory = nullptr) {
    if (outNoMemory) *outNoMemory = false;
    const char *err = nullptr;
    if (!runtimeLoad(robot, text, motionHooks(), &err)) {
        if (outNoMemory && err && !strcmp(err, "NoMemory")) *outNoMemory = true;
        Serial.printf("JSON odrzucony: %s\n", err ? err : "");
        return false;
    }
    return true;
}


void formatPadModel(ControllerPtr ctl, char *out, size_t outSize) {
    if (!ctl || outSize == 0) return;
    ControllerProperties props = ctl->getProperties();
    int model = ctl->getModel();
    // E4:17:D8 to oficjalny prefiks MAC (OUI) 8BitDo — odróżnia 8BitDo w trybie S od Switch Pro.
    bool is8BitDoOui = (props.btaddr[0] == 0xE4 && props.btaddr[1] == 0x17 && props.btaddr[2] == 0xD8);
    if (props.name[0] != '\0' &&
        (model == Controller::CONTROLLER_TYPE_EightBitdoController || strncmp(props.name, "8BitDo", 6) == 0)) {
        strncpy(out, props.name, outSize - 1);
    } else if (model == Controller::CONTROLLER_TYPE_SwitchProController && is8BitDoOui) {
        strncpy(out, "8BitDo", outSize - 1);
    } else {
        strncpy(out, ctl->getModelName().c_str(), outSize - 1);
    }
    out[outSize - 1] = '\0';
}

void formatPadMac(const uint8_t btaddr[6], char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             btaddr[0], btaddr[1], btaddr[2], btaddr[3], btaddr[4], btaddr[5]);
}

bool normalizePadMac(const char *src, char out[18]) {
    if (!src || strlen(src) != 17) return false;
    for (int i = 0; i < 17; i++) {
        char c = src[i];
        if ((i % 3) == 2) {
            if (c != ':') return false;
            out[i] = ':';
        } else {
            if (c >= '0' && c <= '9') out[i] = c;
            else if (c >= 'A' && c <= 'F') out[i] = c;
            else if (c >= 'a' && c <= 'f') out[i] = (char)(c - 'a' + 'A');
            else return false;
        }
    }
    out[17] = '\0';
    return true;
}

int findPadMapIndex(const char *mac) {
    if (!mac || !mac[0]) return -1;
    for (int i = 0; i < padMapCount; i++) {
        if (!strcmp(padMaps[i].mac, mac)) return i;
    }
    return -1;
}

void applyPadMapForMac(const char *mac) {
    int idx = findPadMapIndex(mac);
    if (idx >= 0 && runtimeValidButtonMap(padMaps[idx].map)) {
        memcpy(activePadMap, padMaps[idx].map, BTN_COUNT);
    } else {
        runtimeIdentityButtonMap(activePadMap);
    }
}

void formatPadMapArrayJson(const uint8_t map[BTN_COUNT], char *out, size_t outSize) {
    snprintf(out, outSize, "[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]",
             (unsigned)map[0], (unsigned)map[1], (unsigned)map[2], (unsigned)map[3],
             (unsigned)map[4], (unsigned)map[5], (unsigned)map[6], (unsigned)map[7],
             (unsigned)map[8], (unsigned)map[9], (unsigned)map[10], (unsigned)map[11]);
}

// Snapshot pada — wołane z btTask zaraz po BP32.update(), pod padLock.
void snapshotPadFromController() {
    bool connected = myController && myController->isConnected();
    padSnap.connected = connected;
    if (!connected) {
        memset(padSnap.rawBtn, 0, sizeof(padSnap.rawBtn));
        memset(padSnap.axis, 0, sizeof(padSnap.axis));
        padSnap.model[0] = '\0';
        padSnap.mac[0] = '\0';
        padSnap.battery = 0;
        return;
    }
    ControllerProperties props = myController->getProperties();
    formatPadMac(props.btaddr, padSnap.mac);
    formatPadModel(myController, padSnap.model, sizeof(padSnap.model));
    padSnap.battery = myController->battery();
    padSnap.axis[0] = myController->axisX();
    padSnap.axis[1] = myController->axisY();
    padSnap.axis[2] = myController->axisRX();
    padSnap.axis[3] = myController->axisRY();
    // Tryb S oraz Switch 2 Pro zgłaszają układ Nintendo (A po prawej).
    int model = myController->getModel();
    bool nintendo = model == Controller::CONTROLLER_TYPE_SwitchProController ||
                    model == Controller::CONTROLLER_TYPE_Switch2ProController;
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

void syncActivePadMap() {
    bool connected = false;
    char mac[18] = "";
    if (padLock && xSemaphoreTake(padLock, pdMS_TO_TICKS(2)) == pdTRUE) {
        connected = padSnap.connected;
        if (connected) {
            strncpy(mac, padSnap.mac, sizeof(mac) - 1);
            mac[sizeof(mac) - 1] = '\0';
        }
        xSemaphoreGive(padLock);
    } else if (!padLock) {
        connected = padSnap.connected;
        if (connected) {
            strncpy(mac, padSnap.mac, sizeof(mac) - 1);
            mac[sizeof(mac) - 1] = '\0';
        }
    } else {
        return;
    }
    if (!connected) {
        if (activePadMac[0] != '\0') {
            activePadMac[0] = '\0';
            runtimeIdentityButtonMap(activePadMap);
        }
        return;
    }
    if (strcmp(mac, activePadMac) != 0) {
        strncpy(activePadMac, mac, sizeof(activePadMac) - 1);
        activePadMac[sizeof(activePadMac) - 1] = '\0';
        applyPadMapForMac(activePadMac);
        if (!runtimeIsIdentityButtonMap(activePadMap)) {
            noteSysf(false, "PADMAP load %s", activePadMac);
        }
    }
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
    for (int i = 0; i < pendingCount; i++) {
        bool isPadOff = strncmp(pending[i], "PAD off", 7) == 0;
        noteSys(pending[i], isPadOff);
    }
}

void pollPadButtons() {
    unsigned long now = millis();
    if (!padSnap.connected) {
        for (int i = 0; i < BTN_COUNT; i++) {
            if (!btnStable[i] && !btnLastRaw[i]) continue;
            if (btnStable[i]) {
                char line[40];
                snprintf(line, sizeof(line), "BTN %s up", runtimeButtonName(i));
                noteTele(line, true);
            }
            btnStable[i] = false;
            btnLastRaw[i] = false;
            btnChangeAt[i] = now;
        }
        return;
    }
    bool mapped[BTN_COUNT];
    runtimeApplyButtonMap(padSnap.rawBtn, activePadMap, mapped);
    for (int i = 0; i < BTN_COUNT; i++) {
        if (btnStable[i]) lastMotionActivityMs = now;
        bool raw = mapped[i];
        if (raw == btnLastRaw[i]) continue;
        lastMotionActivityMs = now;
        unsigned long held = now - btnChangeAt[i];
        if (held > 0 && held < BTN_DEBOUNCE_MS) {
            btnGlitchN[i]++;
            if (now - btnGlitchLogAt[i] > 400) {
                char line[56];
                snprintf(line, sizeof(line), "BTN %s glitch x%u %lums",
                         runtimeButtonName(i), (unsigned)btnGlitchN[i], held);
                noteTele(line, false);
                btnGlitchN[i] = 0;
                btnGlitchLogAt[i] = now;
            }
        }
        btnLastRaw[i] = raw;
        btnChangeAt[i] = now;
        btnStable[i] = raw;
        char line[40];
        snprintf(line, sizeof(line), "BTN %s %s", runtimeButtonName(i), raw ? "down" : "up");
        noteTele(line, false);
    }
}

void restorePreviousProgram() {
    if (editorOk && LittleFS.exists(PROGRAM_PATH)) {
        File oldFile = LittleFS.open(PROGRAM_PATH, "r");
        if (oldFile) {
            robot.program.clear();
            DeserializationError err = deserializeJson(robot.program, oldFile);
            oldFile.close();
            if (!err && robot.program["loops"].is<JsonArray>()) {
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
        cachedNvsFree = prefs.freeEntries();
        prefs.end();
    }
    if (hasOld && prefs.begin("atom", false)) {
        prefs.remove("prog");
        cachedNvsFree = prefs.freeEntries();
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
    cachedNvsFree = prefs.freeEntries();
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
            unsigned loopsCount = (unsigned)robot.program["loops"].as<JsonArray>().size();
            noteSysf(false, "LOAD saved fs len=%u loops=%u hash=%s",
                     (unsigned)saved.length(), loopsCount, ramProgHash);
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
                    noteSysf(false, "LOAD recovered tmp->fs len=%u hash=%s",
                             (unsigned)saved.length(), ramProgHash);
                } else {
                    savedProgBytes = 0;
                    savedProgHash[0] = '\0';
                    progSaved = false;
                    noteSysf(false, "LOAD tmp rename_fail len=%u hash=%s",
                             (unsigned)saved.length(), ramProgHash);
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
        cachedNvsFree = prefs.freeEntries();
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
                noteSysf(false, "LOAD migrated nvs->fs len=%u hash=%s",
                         (unsigned)legacy.length(), ramProgHash);
                Serial.printf("Zmigrowano program z NVS do LittleFS (%u B, %s) i zwolniono NVS\n",
                              (unsigned)legacy.length(), ramProgHash);
            } else {
                savedProgBytes = legacy.length();
                strcpy(savedProgHash, ramProgHash);
                progSaved = true;
                noteSysf(false, "LOAD nvs migrate_err=%s len=%u",
                         migErr.c_str(), (unsigned)legacy.length());
                Serial.printf("UWAGA: migracja NVS->LittleFS nieudana (%s), zostawiono w NVS\n", migErr.c_str());
            }
        } else {
            savedProgBytes = legacy.length();
            strcpy(savedProgHash, ramProgHash);
            progSaved = true;
            noteSysf(false, "LOAD nvs no_fs len=%u hash=%s",
                     (unsigned)legacy.length(), ramProgHash);
            Serial.printf("Program z NVS (brak LittleFS), %u B (%s)\n", (unsigned)legacy.length(), ramProgHash);
        }
        return;
    }

    const char *demoReason = (!editorOk) ? "no_fs" : (LittleFS.exists(PROGRAM_PATH) ? "corrupt_fs" : "empty");
    loadProgramText(DEMO_JSON);
    String compact;
    serializeJson(robot.program, compact);
    ramProgBytes = compact.length();
    formatHash32(fnv1a32((const uint8_t *)compact.c_str(), compact.length()), ramProgHash);
    savedProgBytes = 0;
    savedProgHash[0] = '\0';
    progSaved = false;
    noteSysf(false, "LOAD demo reason=%s fs_free=%u nvs_free=%u",
             demoReason, (unsigned)cachedFsFree, (unsigned)cachedNvsFree);
    Serial.println("Program demo: zielona kropka, przycisk Atoma -> czerwone serce");
}

bool parsePadMapsJson(const String &body) {
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc.is<JsonObject>()) {
        return false;
    }
    padMapCount = 0;
    JsonObject obj = doc.as<JsonObject>();
    for (JsonPair kv : obj) {
        if (padMapCount >= MAX_PAD_MAPS) break;
        char mac[18];
        if (!normalizePadMac(kv.key().c_str(), mac)) continue;
        if (!kv.value().is<JsonArray>()) continue;
        JsonArray arr = kv.value().as<JsonArray>();
        if (arr.size() != BTN_COUNT) continue;
        uint8_t candidate[BTN_COUNT];
        bool ok = true;
        for (int i = 0; i < BTN_COUNT; i++) {
            int v = arr[i] | -1;
            if (v < 0 || v >= BTN_COUNT) {
                ok = false;
                break;
            }
            candidate[i] = (uint8_t)v;
        }
        if (!ok || !runtimeValidButtonMap(candidate) || runtimeIsIdentityButtonMap(candidate)) continue;
        strncpy(padMaps[padMapCount].mac, mac, sizeof(padMaps[padMapCount].mac) - 1);
        padMaps[padMapCount].mac[sizeof(padMaps[padMapCount].mac) - 1] = '\0';
        memcpy(padMaps[padMapCount].map, candidate, BTN_COUNT);
        padMapCount++;
    }
    return true;
}

bool savePadMaps() {
    String body = "{";
    char arrBuf[48];
    for (int i = 0; i < padMapCount; i++) {
        if (i > 0) body += ',';
        body += '"';
        body += padMaps[i].mac;
        body += "\":";
        formatPadMapArrayJson(padMaps[i].map, arrBuf, sizeof(arrBuf));
        body += arrBuf;
    }
    body += '}';

    if (!editorOk) {
        editorOk = LittleFS.begin(false);
    }
    if (editorOk) {
        if (LittleFS.exists(PADMAPS_TMP_PATH)) LittleFS.remove(PADMAPS_TMP_PATH);
        File tmp = LittleFS.open(PADMAPS_TMP_PATH, "w");
        if (!tmp) return false;
        size_t written = tmp.write((const uint8_t *)body.c_str(), body.length());
        tmp.flush();
        tmp.close();
        if (written != body.length()) {
            LittleFS.remove(PADMAPS_TMP_PATH);
            return false;
        }
        bool renamed = LittleFS.rename(PADMAPS_TMP_PATH, PADMAPS_PATH);
        if (!renamed && LittleFS.exists(PADMAPS_PATH)) {
            LittleFS.remove(PADMAPS_PATH);
            renamed = LittleFS.rename(PADMAPS_TMP_PATH, PADMAPS_PATH);
        }
        if (!renamed) {
            LittleFS.remove(PADMAPS_TMP_PATH);
            return false;
        }
        updateFsStats();
        return true;
    }
    if (!prefs.begin("atom", false)) return false;
    size_t w = prefs.putString("padmaps", body);
    cachedNvsFree = prefs.freeEntries();
    prefs.end();
    return w == body.length();
}

void loadPadMaps() {
    padMapCount = 0;
    runtimeIdentityButtonMap(activePadMap);
    if (editorOk) {
        String saved;
        if (readFileToString(PADMAPS_PATH, saved) && parsePadMapsJson(saved)) {
            if (LittleFS.exists(PADMAPS_TMP_PATH)) LittleFS.remove(PADMAPS_TMP_PATH);
            if (padMapCount > 0) noteSysf(false, "PADMAP loaded=%d fs", padMapCount);
            return;
        }
        if (LittleFS.exists(PADMAPS_TMP_PATH) && readFileToString(PADMAPS_TMP_PATH, saved) && parsePadMapsJson(saved)) {
            if (LittleFS.exists(PADMAPS_PATH)) LittleFS.remove(PADMAPS_PATH);
            LittleFS.rename(PADMAPS_TMP_PATH, PADMAPS_PATH);
            if (padMapCount > 0) noteSysf(false, "PADMAP recovered=%d fs", padMapCount);
            return;
        }
    }
    String fromNvs;
    if (prefs.begin("atom", true)) {
        if (prefs.isKey("padmaps")) fromNvs = prefs.getString("padmaps", "");
        prefs.end();
    }
    if (fromNvs.length() > 0 && parsePadMapsJson(fromNvs)) {
        if (padMapCount > 0) noteSysf(false, "PADMAP loaded=%d nvs", padMapCount);
    }
}

bool setPadMapEntry(const char *mac, const uint8_t map[BTN_COUNT], bool &savedOut) {
    if (!mac || !mac[0] || !runtimeValidButtonMap(map)) {
        savedOut = false;
        return false;
    }
    int idx = findPadMapIndex(mac);
    if (runtimeIsIdentityButtonMap(map)) {
        if (idx >= 0) {
            for (int i = idx; i + 1 < padMapCount; i++) {
                padMaps[i] = padMaps[i + 1];
            }
            padMapCount--;
        }
    } else if (idx >= 0) {
        memcpy(padMaps[idx].map, map, BTN_COUNT);
    } else {
        if (padMapCount >= MAX_PAD_MAPS) {
            for (int i = 0; i + 1 < MAX_PAD_MAPS; i++) {
                padMaps[i] = padMaps[i + 1];
            }
            padMapCount = MAX_PAD_MAPS - 1;
        }
        strncpy(padMaps[padMapCount].mac, mac, sizeof(padMaps[padMapCount].mac) - 1);
        padMaps[padMapCount].mac[sizeof(padMaps[padMapCount].mac) - 1] = '\0';
        memcpy(padMaps[padMapCount].map, map, BTN_COUNT);
        padMapCount++;
    }
    if (activePadMac[0] && !strcmp(activePadMac, mac)) {
        memcpy(activePadMap, map, BTN_COUNT);
    }
    savedOut = savePadMaps();
    return true;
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
    char padMac[18] = "";
    char padBat[8] = "null";
    if (padConnected()) {
        strncpy(model, padSnap.model, sizeof(model) - 1);
        strncpy(padMac, activePadMac[0] ? activePadMac : padSnap.mac, sizeof(padMac) - 1);
        // 0 = nieznany, 1 = pusta, 255 = pełna.
        uint8_t raw = (uint8_t)padSnap.battery;
        if (raw > 0) snprintf(padBat, sizeof(padBat), "%u", (unsigned)((raw - 1) * 100 / 254));
    }
    char padMapJson[48];
    formatPadMapArrayJson(activePadMap, padMapJson, sizeof(padMapJson));
    char body[960];
    snprintf(body, sizeof(body),
             "{\"pad\":%s,\"model\":%s%s%s,\"padId\":%s%s%s,\"padMap\":%s,\"padBattery\":%s,\"voltage\":%s,\"current\":%s,\"charging\":%s,"
             "\"switchHint\":%s,\"motion\":%s,\"imu\":%s,"
             "\"tilt\":[%.1f,%.1f,%.1f],\"ssid\":\"Atom-Studio\",\"ip\":%s%s%s,"
             "\"boot\":%lu,\"nvsFree\":%u,"
             "\"fsOk\":%s,\"fsTotal\":%u,\"fsFree\":%u,"
             "\"progSaved\":%s,\"progBytes\":%u,\"progHash\":%s%s%s,"
             "\"savedBytes\":%u,\"savedHash\":%s%s%s,\"livePort\":81}",
             padConnected() ? "true" : "false",
             model[0] ? "\"" : "",
             model[0] ? model : "null",
             model[0] ? "\"" : "",
             padMac[0] ? "\"" : "",
             padMac[0] ? padMac : "null",
             padMac[0] ? "\"" : "",
             padMapJson,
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
             (unsigned long)bootCount,
             (unsigned)cachedNvsFree,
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

uint16_t currentBtnMask() {
    if (!padSnap.connected) return 0;
    uint16_t mask = 0;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (btnStable[i]) mask |= (uint16_t)(1u << i);
    }
    return mask;
}

size_t formatLiveJson(char *out, size_t cap, bool includeImu) {
    uint16_t b = currentBtnMask();
    uint16_t bl = (uint16_t)(liveBtnLatch | b);
    int ab = atomPressed ? 1 : 0;
    int abl = (liveAtomLatch || atomPressed) ? 1 : 0;
    int ax0 = padSnap.connected ? padSnap.axis[0] : 0;
    int ax1 = padSnap.connected ? padSnap.axis[1] : 0;
    int ax2 = padSnap.connected ? padSnap.axis[2] : 0;
    int ax3 = padSnap.connected ? padSnap.axis[3] : 0;
    float tk = std::isfinite(loopTickSec) ? loopTickSec : 0.01f;
    const char *mxIcon = robot.lastIcon[0] ? robot.lastIcon : "EMPTY";
    const char *mxColor = robot.lastColor[0] ? robot.lastColor : "GREEN";
    if (millis() < matrixHoldUntil) {
        mxIcon = "BT_RESET";
        mxColor = "PURPLE";
    } else if (showingUsbOffX) {
        mxIcon = "USB_OFF";
        mxColor = "RED";
    }
    int n = snprintf(
        out, cap,
        "{\"pad\":%d,\"b\":%u,\"bl\":%u,\"ab\":%d,\"abl\":%d,"
        "\"ax\":[%d,%d,%d,%d],\"tk\":%.3f,"
        "\"sv\":[%d,%d,%d,%d],\"m\":[%d,%d],"
        "\"mx\":[\"%s\",\"%s\"],\"h\":\"%s\"",
        padSnap.connected ? 1 : 0,
        (unsigned)b, (unsigned)bl, ab, abl,
        ax0, ax1, ax2, ax3, tk,
        robot.sentServo[0] < 0 ? -1 : robot.sentServo[0],
        robot.sentServo[1] < 0 ? -1 : robot.sentServo[1],
        robot.sentServo[2] < 0 ? -1 : robot.sentServo[2],
        robot.sentServo[3] < 0 ? -1 : robot.sentServo[3],
        robot.lastMotorLog[0], robot.lastMotorLog[1],
        mxIcon, mxColor, ramProgHash);
    if (n < 0 || (size_t)n >= cap) return 0;
    size_t pos = (size_t)n;
    if (imuOk && includeImu && pos + 64 < cap) {
        int m = snprintf(
            out + pos, cap - pos,
            ",\"t\":[%.1f,%.1f,%.1f],\"g\":[%.1f,%.1f,%.1f]",
            std::isfinite(tiltDeg[0]) ? tiltDeg[0] : 0.0f,
            std::isfinite(tiltDeg[1]) ? tiltDeg[1] : 0.0f,
            std::isfinite(tiltDeg[2]) ? tiltDeg[2] : 0.0f,
            std::isfinite(gyroDps[0]) ? gyroDps[0] : 0.0f,
            std::isfinite(gyroDps[1]) ? gyroDps[1] : 0.0f,
            std::isfinite(gyroDps[2]) ? gyroDps[2] : 0.0f);
        if (m > 0 && pos + (size_t)m < cap) pos += (size_t)m;
    }
    if (pos + 8 < cap) {
        pos += (size_t)snprintf(out + pos, cap - pos, ",\"v\":{");
        bool firstVar = true;
        for (const auto &slot : robot.vars) {
            if (!slot.used || !slot.name[0]) continue;
            if (pos + 48 >= cap) break;
            if (!firstVar) out[pos++] = ',';
            firstVar = false;
            out[pos++] = '"';
            for (const char *p = slot.name; *p && pos + 24 < cap; p++) {
                if (*p == '"' || *p == '\\') out[pos++] = '\\';
                if ((uint8_t)*p >= 0x20) out[pos++] = *p;
            }
            float val = std::isfinite(slot.value) ? slot.value : 0.0f;
            int m = snprintf(out + pos, cap - pos, "\":%.2f", val);
            if (m > 0 && pos + (size_t)m < cap) pos += (size_t)m;
        }
        if (pos + 3 < cap) {
            out[pos++] = '}';
            out[pos++] = '}';
            out[pos] = '\0';
        }
    }
    return pos;
}

void handleLiveSnapshot() {
    bool reqImu = server.hasArg("imu") && server.arg("imu") == "1";
    if (reqImu) livePollImuUntil = millis() + 2500;
    char body[480];
    formatLiveJson(body, sizeof(body), robot.programUsesImu || reqImu);
    liveBtnLatch = 0;
    liveAtomLatch = false;
    sendJson(200, body);
}

bool socketWritableNow(int fd) {
    if (fd < 0) return false;
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    return select(fd + 1, nullptr, &wfds, nullptr, &tv) > 0;
}

void serviceLiveSse() {
    WiFiClient incoming = liveServer.accept();
    if (incoming) {
        if (liveClient) liveClient.stop();
        liveClient = incoming;
        liveClient.setNoDelay(true);
        liveWantsImu = false;

        char reqLine[96] = "";
        size_t rlen = 0;
        unsigned long t0 = millis();
        while (liveClient.connected() && millis() - t0 < 15) {
            if (!liveClient.available()) {
                delay(1);
                continue;
            }
            char c = (char)liveClient.read();
            if (c == '\n') break;
            if (c != '\r' && rlen + 1 < sizeof(reqLine)) reqLine[rlen++] = c;
        }
        reqLine[rlen] = '\0';
        if (strstr(reqLine, "imu=1") != nullptr) liveWantsImu = true;
        while (liveClient.available()) liveClient.read();

        static const char SSE_HDR[] =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Connection: keep-alive\r\n\r\n";
        liveClient.write((const uint8_t *)SSE_HDR, sizeof(SSE_HDR) - 1);
        liveLastSendMs = 0;
        liveLastHash = 0;
        liveBlockedSinceMs = 0;
    }

    if (!liveClient) return;
    if (!liveClient.connected()) {
        liveClient.stop();
        liveWantsImu = false;
        return;
    }

    unsigned long now = millis();
    if (liveLastSendMs != 0 && now - liveLastSendMs < 100) return;

    char json[480];
    size_t jlen = formatLiveJson(json, sizeof(json), robot.programUsesImu || liveWantsImu);
    if (!jlen) return;

    uint32_t h = fnv1a32((const uint8_t *)json, jlen);
    bool changed = (liveLastSendMs == 0) || (h != liveLastHash);
    if (!changed && now - liveLastSendMs < 500) return;

    if (!socketWritableNow(liveClient.fd())) {
        if (liveBlockedSinceMs == 0) liveBlockedSinceMs = now;
        else if (now - liveBlockedSinceMs > 1500) {
            liveClient.stop();
            liveWantsImu = false;
        }
        return;
    }

    char frame[500];
    int flen = snprintf(frame, sizeof(frame), "data: %s\n\n", json);
    if (flen <= 0 || (size_t)flen >= sizeof(frame)) return;
    size_t sent = liveClient.write((const uint8_t *)frame, (size_t)flen);
    if (sent != (size_t)flen) {
        liveClient.stop();
        liveWantsImu = false;
        return;
    }
    liveLastSendMs = now;
    liveLastHash = h;
    liveBlockedSinceMs = 0;
    liveBtnLatch = 0;
    liveAtomLatch = false;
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
        noteSys("UPLOAD err=aborted", true);
        sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"aborted\"}");
        return;
    }
    if (uploadRawTooBig) {
        uploadRawBody = String();
        if (uploadStreamingToFs) LittleFS.remove(PROGRAM_TMP_PATH);
        uploadStreamingToFs = false;
        noteSysf(true, "UPLOAD err=too_big len=%u", (unsigned)uploadRawTotal);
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
            noteSys("UPLOAD err=empty", true);
            sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"empty\"}");
            return;
        }
        if (uploadFsWriteErr || uploadRawWritten != uploadRawTotal) {
            LittleFS.remove(PROGRAM_TMP_PATH);
            updateFsStats();
            const char *errCode = (cachedFsFree < uploadRawTotal + MIN_FS_MARGIN_BYTES) ? "no_space" : "tmp_write_incomplete";
            int st = (!strcmp(errCode, "no_space")) ? 507 : 500;
            noteSysf(true, "SAVE_ERR %s len=%u fs_free=%u", errCode, (unsigned)uploadRawTotal, (unsigned)cachedFsFree);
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
            noteSysf(true, "SAVE_ERR tmp_verify_size len=%u", (unsigned)uploadRawTotal);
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
            noteSysf(true, "SAVE_ERR tmp_verify_hash len=%u", (unsigned)uploadRawTotal);
            sendJson(500, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"tmp_verify_hash\"}");
            return;
        }

        // Krok B: Zwolnij stary AST przed parsowaniem z pliku, z pełnym rollbackiem w razie błędu.
        robot.program.clear();
        File jf = LittleFS.open(PROGRAM_TMP_PATH, "r");
        DeserializationError err = jf ? deserializeJson(robot.program, jf) : DeserializationError::InvalidInput;
        if (jf) jf.close();
        if (err || !robot.program["loops"].is<JsonArray>()) {
            Serial.printf("JSON odrzucony: %s\n", err.c_str());
            LittleFS.remove(PROGRAM_TMP_PATH);
            restorePreviousProgram();
            if (err == DeserializationError::NoMemory) {
                noteSysf(true, "UPLOAD err=too_big_ram len=%u", (unsigned)uploadRawTotal);
                char resp[144];
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                         (unsigned)uploadRawTotal, (unsigned)MAX_PROGRAM_BYTES);
                sendJson(413, resp);
            } else {
                noteSysf(true, "UPLOAD err=bad_json len=%u reason=%s",
                         (unsigned)uploadRawTotal, err ? err.c_str() : "no_loops");
                sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"json\"}");
            }
            return;
        }

        // Krok C: Aktywacja programu w RAM i atomowa podmiana /program.tmp -> /program.json.
        runtimeActivateLoadedProgram(robot, nextUsesImu, motionHooks());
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

        char resp[256];
        if (finalOk) {
            savedProgBytes = uploadRawTotal;
            strcpy(savedProgHash, ramProgHash);
            progSaved = true;
            updateFsStats();
            noteSysf(false, "UPLOAD ok len=%u hash=%s", (unsigned)ramProgBytes, ramProgHash);
            noteSysf(true, "SAVE_OK len=%u fs_free=%u", (unsigned)ramProgBytes, (unsigned)cachedFsFree);
            Serial.printf("Program wgrany i zapisany, %u B (%s)\n", (unsigned)ramProgBytes, ramProgHash);
            snprintf(resp, sizeof(resp),
                     "{\"ok\":true,\"runningInRam\":true,\"saved\":true,\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
                     (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
            sendJson(200, resp);
            return;
        }

        progSaved = false;
        updateFsStats();
        noteSysf(true, "SAVE_ERR rename_failed len=%u fs_free=%u",
                 (unsigned)ramProgBytes, (unsigned)cachedFsFree);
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
        noteSys("UPLOAD err=ram_full", true);
        sendJson(507, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"ram_full\"}");
        return;
    }

    String body = std::move(uploadRawBody);
    uploadRawBody = String();
    if (body.length() == 0 && uploadRawTotal == 0 && server.hasArg("plain")) {
        body = server.arg("plain");
    }
    if (body.length() == 0) {
        noteSys("UPLOAD err=empty", true);
        sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"empty\"}");
        return;
    }
    if (body.length() > MAX_PROGRAM_BYTES) {
        noteSysf(true, "UPLOAD err=too_big len=%u", (unsigned)body.length());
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
            noteSysf(true, "UPLOAD err=too_big_ram len=%u", (unsigned)body.length());
            char resp[144];
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"too_big\",\"bytes\":%u,\"maxBytes\":%u}",
                     (unsigned)body.length(), (unsigned)MAX_PROGRAM_BYTES);
            sendJson(413, resp);
        } else {
            noteSysf(true, "UPLOAD err=bad_json len=%u", (unsigned)body.length());
            sendJson(400, "{\"ok\":false,\"runningInRam\":false,\"saved\":false,\"error\":\"json\"}");
        }
        return;
    }

    ramProgBytes = body.length();
    formatHash32(fnv1a32((const uint8_t *)body.c_str(), body.length()), ramProgHash);

    String saveErr;
    bool saved = saveProgram(body, saveErr);
    char resp[256];
    if (saved) {
        noteSysf(false, "UPLOAD ok len=%u hash=%s", (unsigned)ramProgBytes, ramProgHash);
        noteSysf(true, "SAVE_OK len=%u fs_free=%u nvs_free=%u",
                 (unsigned)ramProgBytes, (unsigned)cachedFsFree, (unsigned)cachedNvsFree);
        Serial.printf("Program wgrany i zapisany, %u B (%s)\n", (unsigned)ramProgBytes, ramProgHash);
        snprintf(resp, sizeof(resp),
                 "{\"ok\":true,\"runningInRam\":true,\"saved\":true,\"bytes\":%u,\"hash\":\"%s\",\"fsFree\":%u}",
                 (unsigned)ramProgBytes, ramProgHash, (unsigned)cachedFsFree);
        sendJson(200, resp);
        return;
    }

    progSaved = (savedProgHash[0] != '\0' && savedProgBytes == ramProgBytes && strcmp(savedProgHash, ramProgHash) == 0);
    noteSysf(true, "SAVE_ERR %s len=%u fs_free=%u",
             saveErr.c_str(), (unsigned)ramProgBytes, (unsigned)cachedFsFree);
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
    noteSys("BT forget", true);
    sendJson(200, "{\"ok\":true}");
}

void handlePadMapGet() {
    syncActivePadMap();
    char mapJson[48];
    formatPadMapArrayJson(activePadMap, mapJson, sizeof(mapJson));
    char model[32] = "";
    char padMac[18] = "";
    if (padConnected()) {
        strncpy(model, padSnap.model, sizeof(model) - 1);
        strncpy(padMac, activePadMac[0] ? activePadMac : padSnap.mac, sizeof(padMac) - 1);
    }
    bool custom = !runtimeIsIdentityButtonMap(activePadMap);
    char body[256];
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"pad\":%s,\"padId\":%s%s%s,\"model\":%s%s%s,\"map\":%s,\"custom\":%s,\"savedCount\":%d}",
             padConnected() ? "true" : "false",
             padMac[0] ? "\"" : "",
             padMac[0] ? padMac : "null",
             padMac[0] ? "\"" : "",
             model[0] ? "\"" : "",
             model[0] ? model : "null",
             model[0] ? "\"" : "",
             mapJson,
             custom ? "true" : "false",
             padMapCount);
    sendJson(200, body);
}

void handlePadMapPost() {
    syncActivePadMap();
    String raw = server.hasArg("plain") ? server.arg("plain") : "";
    if (raw.length() == 0 || raw.length() > 512) {
        sendJson(400, "{\"ok\":false,\"error\":\"bad_body\"}");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, raw) != DeserializationError::Ok || !doc.is<JsonObject>()) {
        sendJson(400, "{\"ok\":false,\"error\":\"json\"}");
        return;
    }
    char targetMac[18] = "";
    const char *reqPadId = doc["padId"] | "";
    if (reqPadId[0]) {
        if (!normalizePadMac(reqPadId, targetMac)) {
            sendJson(400, "{\"ok\":false,\"error\":\"invalid_pad_id\"}");
            return;
        }
    } else if (activePadMac[0]) {
        strncpy(targetMac, activePadMac, sizeof(targetMac) - 1);
        targetMac[sizeof(targetMac) - 1] = '\0';
    } else {
        sendJson(400, "{\"ok\":false,\"error\":\"no_pad\"}");
        return;
    }

    uint8_t nextMap[BTN_COUNT];
    if (doc["reset"] | false) {
        runtimeIdentityButtonMap(nextMap);
    } else {
        if (!doc["map"].is<JsonArray>()) {
            sendJson(400, "{\"ok\":false,\"error\":\"missing_map\"}");
            return;
        }
        JsonArray arr = doc["map"].as<JsonArray>();
        if (arr.size() != BTN_COUNT) {
            sendJson(400, "{\"ok\":false,\"error\":\"invalid_map\"}");
            return;
        }
        for (int i = 0; i < BTN_COUNT; i++) {
            int v = arr[i] | -1;
            if (v < 0 || v >= BTN_COUNT) {
                sendJson(400, "{\"ok\":false,\"error\":\"invalid_map\"}");
                return;
            }
            nextMap[i] = (uint8_t)v;
        }
        if (!runtimeValidButtonMap(nextMap)) {
            sendJson(400, "{\"ok\":false,\"error\":\"invalid_map\"}");
            return;
        }
    }

    bool saved = false;
    if (!setPadMapEntry(targetMac, nextMap, saved)) {
        sendJson(400, "{\"ok\":false,\"error\":\"invalid_map\"}");
        return;
    }
    bool custom = !runtimeIsIdentityButtonMap(nextMap);
    noteSysf(false, "PADMAP %s %s saved=%d", custom ? "set" : "reset", targetMac, saved ? 1 : 0);

    char mapJson[48];
    formatPadMapArrayJson(nextMap, mapJson, sizeof(mapJson));
    char resp[224];
    snprintf(resp, sizeof(resp),
             "{\"ok\":true,\"saved\":%s,\"padId\":\"%s\",\"map\":%s,\"custom\":%s,\"savedCount\":%d}",
             saved ? "true" : "false",
             targetMac,
             mapJson,
             custom ? "true" : "false",
             padMapCount);
    sendJson(200, resp);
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
            noteSys("BT forget", true);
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
    char modelName[24];
    formatPadModel(ctl, modelName, sizeof(modelName));
    ControllerProperties props = ctl->getProperties();
    char line[56];
    snprintf(line, sizeof(line), "PAD on %s [%02X:%02X:%02X]",
             modelName, props.btaddr[0], props.btaddr[1], props.btaddr[2]);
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

    size_t nvsFree = 0;
    if (prefs.begin("atom", false)) {
        bootCount = prefs.getUInt("boot", 0) + 1;
        prefs.putUInt("boot", bootCount);
        nvsFree = prefs.freeEntries();
        prefs.end();
    }
    cachedNvsFree = nvsFree;

    editorOk = LittleFS.begin(false);
    updateFsStats();
    Serial.println(editorOk ? "Edytor jest w pamieci Atoma" : "Brak edytora w pamieci Atoma");
    loadLog();
    dumpLog();
    esp_reset_reason_t rst = esp_reset_reason();
    noteSysf(false, "BOOT #%lu rst=%s(%d) hw=%d/%d/%d",
             (unsigned long)bootCount, resetReasonName(rst), (int)rst,
             motionOk ? 1 : 0, inaOk ? 1 : 0, imuOk ? 1 : 0);
    noteSysf(false, "FS ok=%d free=%u/%u nvs_free=%u",
             editorOk ? 1 : 0, (unsigned)cachedFsFree, (unsigned)cachedFsTotal, (unsigned)nvsFree);
    if (!WIFI_NETWORK_COUNT) {
        noteSysf(false, "WIFI ap %s", WiFi.softAPIP().toString().c_str());
    }

    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/status", HTTP_OPTIONS, handleOptions);
    server.on("/api/live", HTTP_GET, handleLiveSnapshot);
    server.on("/api/live", HTTP_OPTIONS, handleOptions);
    server.on("/api/upload", HTTP_POST, handleUpload, handleUploadRaw);
    server.on("/api/upload", HTTP_OPTIONS, handleOptions);
    server.on("/api/program", HTTP_GET, handleProgram);
    server.on("/api/program", HTTP_OPTIONS, handleOptions);
    server.on("/api/log", HTTP_GET, handleLog);
    server.on("/api/log", HTTP_OPTIONS, handleOptions);
    server.on("/api/btforget", HTTP_POST, handleBtForget);
    server.on("/api/btforget", HTTP_GET, handleBtForget);
    server.on("/api/btforget", HTTP_OPTIONS, handleOptions);
    server.on("/api/padmap", HTTP_GET, handlePadMapGet);
    server.on("/api/padmap", HTTP_POST, handlePadMapPost);
    server.on("/api/padmap", HTTP_OPTIONS, handleOptions);
    server.on("/", HTTP_GET, handleEditorRoot);
    if (editorOk) server.serveStatic("/", LittleFS, "/");
    server.begin();
    liveServer.begin();
    liveServer.setNoDelay(true);

    loadPadMaps();
    loadStoredOrDemo();
    saveLog();
    padLock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(btTask, "bt", 8192, nullptr, 5, nullptr, 1);
    Serial.println("Szukam pada (8BitDo Lite 2 / Nintendo Switch 2 Pro, przycisk parowania 3 s)");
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
            logNote(line);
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
        logNote("WIFI off");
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
    syncActivePadMap();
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
    liveBtnLatch |= currentBtnMask();
    if (atomPressed) liveAtomLatch = true;
    serviceLiveSse();
    serviceHomeWifi();

    static unsigned long lastTick = 0;
    static unsigned long lastProgramUs = 0;
    static unsigned long lastVolt = 0;
    static unsigned long lastLog = 0;

    // Z padem: pętla programu co 5 ms, bez pada: 10 ms.
    unsigned long frameMs = padSnap.connected ? 5 : 10;
    if (now - lastTick >= frameMs) {
        lastTick = now;
        bool wantImu = robot.programUsesImu ||
                       (liveWantsImu && liveClient && liveClient.connected()) ||
                       (now < livePollImuUntil);
        if (wantImu) pollImu();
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
    if (padSnap.connected) {
        for (int k = 0; k < 4; k++) {
            if (abs(padSnap.axis[k]) > 48) {
                lastMotionActivityMs = now;
                break;
            }
        }
    }
    bool saveBackoffOk = (lastSaveLogFailMs == 0) || (now - lastSaveLogFailMs >= 5000);
    if (sysLogDirty && saveBackoffOk) {
        if (!padSnap.connected) {
            if (now - sysDirtySince >= 300) saveLog();
        } else {
            bool idleMotion = (now - lastMotionActivityMs >= 600);
            bool pastConnect = (now - padConnectedAt >= 600);
            bool safetyTimeout = (now - sysDirtySince >= 10000);
            if ((pastConnect && idleMotion) || safetyTimeout) {
                saveLog();
            }
        }
    }
    if (now - lastLog >= 3000) {
        lastLog = now;
        if (!padSnap.connected && saveBackoffOk) saveLog();
        // Serial przy padzie pomijamy — UART potrafi przyciąć pętlę.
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
