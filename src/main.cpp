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

void applyServo(int channel, int angle) {
    if (channel < 1) channel = 1;
    if (channel > 4) channel = 4;
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    writeMotion((uint8_t)(channel - 1), (uint8_t)angle);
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
    return myController && myController->isConnected();
}

int axisOf(const char *name) {
    if (!padConnected() || !name) return 0;
    int raw = 0;
    if (!strcmp(name, "L↔") || !strcmp(name, "LX")) raw = myController->axisX();
    else if (!strcmp(name, "L↕") || !strcmp(name, "LY")) raw = myController->axisY();
    else if (!strcmp(name, "R↔") || !strcmp(name, "RX")) raw = myController->axisRX();
    else if (!strcmp(name, "R↕") || !strcmp(name, "RY")) raw = myController->axisRY();
    if (abs(raw) < STICK_DEADZONE) return 0;
    return raw;
}

bool buttonOf(const char *name) {
    if (!padConnected() || !name) return false;
    // Tryb S zgłasza układ Nintendo (A po prawej). Na obudowie Lite 2 litery są jak w Xboxie.
    bool nintendo = myController->getModel() == Controller::CONTROLLER_TYPE_SwitchProController;
    if (!strcmp(name, "A")) return nintendo ? myController->b() : myController->a();
    if (!strcmp(name, "B")) return nintendo ? myController->a() : myController->b();
    if (!strcmp(name, "X")) return nintendo ? myController->y() : myController->x();
    if (!strcmp(name, "Y")) return nintendo ? myController->x() : myController->y();
    if (!strcmp(name, "L1")) return myController->l1();
    if (!strcmp(name, "R1")) return myController->r1();
    if (!strcmp(name, "L2")) return myController->l2();
    if (!strcmp(name, "R2")) return myController->r2();
    uint8_t dpad = myController->dpad();
    if (!strcmp(name, "UP")) return dpad & DPAD_UP;
    if (!strcmp(name, "DOWN")) return dpad & DPAD_DOWN;
    if (!strcmp(name, "LEFT")) return dpad & DPAD_LEFT;
    if (!strcmp(name, "RIGHT")) return dpad & DPAD_RIGHT;
    return false;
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
        strncpy(model, myController->getModelName().c_str(), sizeof(model) - 1);
        // 0 = nieznany, 1 = pusta, 255 = pełna.
        uint8_t raw = myController->battery();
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
            Serial.println("Dlugie wcisniecie: czyszczenie kluczy Bluetooth");
            BP32.forgetBluetoothKeys();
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
    Serial.printf("Pad polaczony: %s\n", ctl->getModelName().c_str());
}

void onDisconnectedController(ControllerPtr ctl) {
    if (myController != ctl) return;
    myController = nullptr;
    stopMotors();
    Serial.println("Pad odlaczony");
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
    WiFi.setSleep(true);
    // Skanowanie pada przegrywa z Wi-Fi. Dopóki pada nie ma, radio oddaje więcej czasu Bluetooth.
    esp_coex_preference_set(ESP_COEX_PREFER_BT);
    WiFi.setAutoReconnect(true);
    WiFi.setHostname("atom");
    WiFi.softAP(AP_SSID);
    Serial.printf("Wi-Fi %s  http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
    if (WIFI_SSID[0]) {
        WiFi.begin(WIFI_SSID, WIFI_PASS);
        Serial.printf("Lacze z %s...\n", WIFI_SSID);
    }
    if (MDNS.begin("atom")) Serial.println("mDNS: http://atom.local");
    BP32.enableNewBluetoothConnections(true);

    editorOk = LittleFS.begin(false);
    Serial.println(editorOk ? "Edytor jest w pamieci Atoma" : "Brak edytora w pamieci Atoma");

    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/status", HTTP_OPTIONS, handleOptions);
    server.on("/api/upload", HTTP_POST, handleUpload);
    server.on("/api/upload", HTTP_OPTIONS, handleOptions);
    server.on("/api/program", HTTP_GET, handleProgram);
    server.on("/api/program", HTTP_OPTIONS, handleOptions);
    server.on("/", HTTP_GET, handleEditorRoot);
    if (editorOk) server.serveStatic("/", LittleFS, "/");
    server.begin();

    loadStoredOrDemo();
    Serial.println("Szukam pada 8BitDo (tryb S lub D, przycisk parowania 3 s)");
}

void serviceHomeWifi() {
    if (!WIFI_SSID[0]) return;
    static bool announced = false;
    static unsigned long lastTry = 0;
    if (WiFi.status() == WL_CONNECTED) {
        if (!announced) {
            announced = true;
            Serial.printf("Domowe Wi-Fi: http://%s/\n", WiFi.localIP().toString().c_str());
            MDNS.end();
            if (MDNS.begin("atom")) Serial.println("mDNS: http://atom.local");
        }
        return;
    }
    if (announced) {
        announced = false;
        Serial.println("Domowe Wi-Fi zerwane");
    }
    unsigned long now = millis();
    if (now - lastTry < 8000) return;
    lastTry = now;
    WiFi.begin(WIFI_SSID, WIFI_PASS);
}

// „logaxes 20” na szeregowym: surowe osie obu gałek, co 20 ms, bez martwej strefy.
static unsigned long axisLogUntil = 0;
static unsigned long axisLogTick = 0;
static char axisCmd[24];
static uint8_t axisCmdLen = 0;

static int axisLogSeconds(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    if (*s < '0' || *s > '9') return 20;
    int sec = 0;
    while (*s >= '0' && *s <= '9') {
        sec = sec * 10 + (*s - '0');
        if (sec > 60) return 60;
        s++;
    }
    if (sec < 5) return 5;
    return sec;
}

static void pollStickCapture() {
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            axisCmd[axisCmdLen] = '\0';
            if (axisCmdLen >= 7 && strncmp(axisCmd, "logaxes", 7) == 0) {
                int sec = axisLogSeconds(axisCmd + 7);
                axisLogUntil = millis() + (unsigned long)sec * 1000UL;
                axisLogTick = 0;
                Serial.printf("AXBEGIN %d\n", sec);
                if (padConnected()) Serial.printf("AXMODEL %s\n", myController->getModelName().c_str());
                else Serial.println("AXMODEL -");
            }
            axisCmdLen = 0;
        } else if (axisCmdLen < sizeof(axisCmd) - 1) {
            axisCmd[axisCmdLen++] = c;
        }
    }

    if (axisLogUntil == 0) return;
    unsigned long now = millis();
    if ((long)(now - axisLogUntil) >= 0) {
        axisLogUntil = 0;
        Serial.println("AXEND");
        return;
    }
    if (axisLogTick != 0 && now - axisLogTick < 20) return;
    axisLogTick = now;
    int on = 0, lx = 0, ly = 0, rx = 0, ry = 0;
    if (padConnected()) {
        on = 1;
        lx = myController->axisX();
        ly = myController->axisY();
        rx = myController->axisRX();
        ry = myController->axisRY();
    }
    Serial.printf("AX %d %d %d %d %d\n", on, lx, ly, rx, ry);
}

void loop() {
    server.handleClient();
    BP32.update();
    pollStickCapture();
    pollButton();
    serviceHomeWifi();

    static bool sawPadData = false;
    static unsigned long lastDiscover = 0;
    static bool radioForPad = false;
    bool connected = padConnected();
    if (connected && myController->hasData()) sawPadData = true;
    if (connected != radioForPad) {
        radioForPad = connected;
        esp_coex_preference_set(connected ? ESP_COEX_PREFER_BALANCE : ESP_COEX_PREFER_BT);
    }
    // Ponowne włączenie skanowania restartuje inquiry. Za często urywa parowanie w połowie.
    if (!connected && millis() - lastDiscover > 20000) {
        lastDiscover = millis();
        BP32.enableNewBluetoothConnections(true);
    }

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
        int lx = 0, ly = 0, btnA = 0, bat = 0;
        String model = "-";
        if (padConnected()) {
            lx = myController->axisX();
            ly = myController->axisY();
            btnA = buttonOf("A") ? 1 : 0;
            bat = myController->battery();
            model = myController->getModelName();
        }
        Serial.printf("pad=%d model=%s data=%d lx=%d ly=%d A=%d bat=%d M1=%d wifi=%s\n",
                      padConnected() ? 1 : 0,
                      model.c_str(),
                      sawPadData ? 1 : 0,
                      lx,
                      ly,
                      btnA,
                      bat,
                      lastMotorLog[0],
                      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "szukam");
        sawPadData = false;
    }
}
