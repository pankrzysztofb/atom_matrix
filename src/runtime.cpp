#include "runtime.h"

#include <cmath>
#include <cstring>
#include <utility>

namespace {

struct IconDef {
    const char* name;
    uint8_t pixels[25];
};

struct NamedColor {
    const char* name;
    uint8_t r, g, b;
};

// Kolory diod. Podgląd w edytorze ma inne RED i BLUE; tu zostają wartości z matrycy.
static const NamedColor COLORS[] = {
    {"RED", 255, 0, 0},
    {"BLUE", 0, 90, 255},
    {"YELLOW", 255, 190, 0},
    {"PURPLE", 170, 0, 255},
    {"ORANGE", 255, 90, 0},
    {"WHITE", 255, 255, 255},
    {"GREEN", 0, 220, 40},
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

// 1 = żółty, 2 = pomarańcz (dziób i łapki). Pole color jest ignorowane.
static const uint8_t CHICKEN_PX[25] = {
    0, 1, 1, 0, 0,
    1, 1, 0, 1, 0,
    1, 1, 1, 1, 2,
    1, 1, 1, 1, 0,
    2, 0, 0, 2, 0
};

static const char* BTN_NAMES[RUNTIME_BUTTONS] = {
    "A", "B", "X", "Y", "L1", "R1", "L2", "R2", "UP", "DOWN", "LEFT", "RIGHT"
};

struct EvalCtx {
    ProgramRuntime* rt;
    const RobotInput* in;
    RuntimeHooks hooks;
};

void colorRgb(const char* name, uint8_t* r, uint8_t* g, uint8_t* b) {
    if (name) {
        for (const auto& c : COLORS) {
            if (!strcmp(c.name, name)) {
                *r = c.r;
                *g = c.g;
                *b = c.b;
                return;
            }
        }
    }
    *r = 0;
    *g = 220;
    *b = 40;
}

void paint(EvalCtx& ctx, int index, uint8_t r, uint8_t g, uint8_t b) {
    if (ctx.hooks.setPixel) ctx.hooks.setPixel(ctx.hooks.ctx, index, r, g, b);
}

void clearMatrix(EvalCtx& ctx) {
    if (ctx.hooks.clearMatrix) ctx.hooks.clearMatrix(ctx.hooks.ctx);
}

void writeReg(EvalCtx& ctx, uint8_t reg, uint8_t value) {
    if (ctx.hooks.writeMotion) ctx.hooks.writeMotion(ctx.hooks.ctx, reg, value);
}

void applyMotor(EvalCtx& ctx, int channel, int speed) {
    if (channel < 1) channel = 1;
    if (channel > 2) channel = 2;
    if (speed > 127) speed = 127;
    if (speed < -127) speed = -127;
    int idx = channel - 1;
    if (ctx.rt->sentMotor[idx] == speed) return;
    ctx.rt->sentMotor[idx] = speed;
    writeReg(ctx, (uint8_t)(0x20 + idx), (uint8_t)(int8_t)speed);
}

void applyServo(EvalCtx& ctx, int channel, int angle) {
    if (channel < 1) channel = 1;
    if (channel > 4) channel = 4;
    if (angle < 0) angle = 0;
    if (angle > 180) angle = 180;
    int idx = channel - 1;
    if (ctx.rt->sentServo[idx] == angle) return;
    ctx.rt->sentServo[idx] = angle;
    writeReg(ctx, (uint8_t)idx, (uint8_t)angle);
}

void queueMotor(ProgramRuntime& rt, int channel, int speed) {
    if (channel < 1 || channel > 2) return;
    if (speed > 127) speed = 127;
    if (speed < -127) speed = -127;
    rt.frameMotor[channel - 1] = speed;
    rt.frameMotorSet[channel - 1] = true;
}

void drawIcon(EvalCtx& ctx, const char* name, const char* colorName) {
    const char* n = name ? name : "";
    const char* c = colorName ? colorName : "GREEN";
    if (!strcmp(ctx.rt->lastIcon, n) && !strcmp(ctx.rt->lastColor, c) && !ctx.rt->matrixDirty) return;
    strncpy(ctx.rt->lastIcon, n, sizeof(ctx.rt->lastIcon) - 1);
    ctx.rt->lastIcon[sizeof(ctx.rt->lastIcon) - 1] = '\0';
    strncpy(ctx.rt->lastColor, c, sizeof(ctx.rt->lastColor) - 1);
    ctx.rt->lastColor[sizeof(ctx.rt->lastColor) - 1] = '\0';

    clearMatrix(ctx);
    if (n[0] && !strcmp(n, "CHICKEN")) {
        uint8_t yr, yg, yb, orr, og, ob;
        colorRgb("YELLOW", &yr, &yg, &yb);
        colorRgb("ORANGE", &orr, &og, &ob);
        for (int i = 0; i < 25; i++) {
            if (CHICKEN_PX[i] == 1) paint(ctx, i, yr, yg, yb);
            else if (CHICKEN_PX[i] == 2) paint(ctx, i, orr, og, ob);
        }
        ctx.rt->matrixDirty = true;
        return;
    }
    const uint8_t* pixels = nullptr;
    for (const auto& icon : ICONS) {
        if (!strcmp(icon.name, n)) {
            pixels = icon.pixels;
            break;
        }
    }
    uint8_t r, g, b;
    colorRgb(c, &r, &g, &b);
    if (!pixels) {
        ctx.rt->matrixDirty = true;
        return;
    }
    for (int i = 0; i < 25; i++) {
        if (pixels[i]) paint(ctx, i, r, g, b);
    }
    ctx.rt->matrixDirty = true;
}

float getVar(const ProgramRuntime& rt, const char* name) {
    if (!name || !name[0]) return 0;
    for (const auto& slot : rt.vars) {
        if (slot.used && !strcmp(slot.name, name)) return slot.value;
    }
    return 0;
}

void setVar(ProgramRuntime& rt, const char* name, float value) {
    if (!name || !name[0]) return;
    VarSlot* freeSlot = nullptr;
    for (auto& slot : rt.vars) {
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

int axisOf(const RobotInput& in, const char* name) {
    if (!in.padConnected || !name) return 0;
    if (!strcmp(name, "L↔") || !strcmp(name, "LX")) return in.axis[0];
    if (!strcmp(name, "L↕") || !strcmp(name, "LY")) return in.axis[1];
    if (!strcmp(name, "R↔") || !strcmp(name, "RX")) return in.axis[2];
    if (!strcmp(name, "R↕") || !strcmp(name, "RY")) return in.axis[3];
    return 0;
}

bool buttonOf(const RobotInput& in, const char* name) {
    if (!name) return false;
    for (int i = 0; i < RUNTIME_BUTTONS; i++) {
        if (!strcmp(BTN_NAMES[i], name)) return in.button[i];
    }
    return false;
}

float axisSensor(bool ready, const float values[3], const char* axis) {
    if (!ready || !axis) return 0;
    if (!strcmp(axis, "X")) return values[0];
    if (!strcmp(axis, "Y")) return values[1];
    if (!strcmp(axis, "Z")) return values[2];
    return 0;
}

float numOf(EvalCtx& ctx, JsonVariant v);
bool truthOf(EvalCtx& ctx, JsonVariant v);

float numOf(EvalCtx& ctx, JsonVariant v) {
    if (v.isNull()) return 0;
    if (v.is<bool>()) return v.as<bool>() ? 1.0f : 0.0f;
    if (v.is<float>() || v.is<int>() || v.is<double>()) return v.as<float>();
    if (!v.is<JsonObject>()) return 0;
    JsonObject o = v.as<JsonObject>();
    const char* type = o["type"] | "";
    if (!strcmp(type, "number")) return o["value"] | 0.0f;
    if (!strcmp(type, "bool")) return (o["value"] | false) ? 1.0f : 0.0f;
    if (!strcmp(type, "axis")) return (float)axisOf(*ctx.in, o["axis"] | "");
    if (!strcmp(type, "tilt")) return axisSensor(ctx.in->imuOk, ctx.in->tilt, o["axis"] | "Y");
    if (!strcmp(type, "gyro")) return axisSensor(ctx.in->imuOk, ctx.in->gyro, o["axis"] | "Y");
    if (!strcmp(type, "tick")) return ctx.in->tickSec;
    if (!strcmp(type, "var")) return getVar(*ctx.rt, o["name"] | "");
    if (!strcmp(type, "map")) {
        float x = numOf(ctx, o["value"]);
        float in0 = numOf(ctx, o["in"][0]);
        float in1 = numOf(ctx, o["in"][1]);
        float out0 = numOf(ctx, o["out"][0]);
        float out1 = numOf(ctx, o["out"][1]);
        if (fabsf(in1 - in0) < 0.0001f) return out0;
        return out0 + ((x - in0) / (in1 - in0)) * (out1 - out0);
    }
    if (!strcmp(type, "arith")) {
        float a = numOf(ctx, o["a"]);
        float b = numOf(ctx, o["b"]);
        const char* op = o["op"] | "+";
        if (!strcmp(op, "-")) return a - b;
        if (!strcmp(op, "*")) return a * b;
        if (!strcmp(op, "/")) return fabsf(b) < 0.0001f ? 0 : a / b;
        return a + b;
    }
    return truthOf(ctx, v) ? 1.0f : 0.0f;
}

bool truthOf(EvalCtx& ctx, JsonVariant v) {
    if (v.isNull()) return false;
    if (v.is<bool>()) return v.as<bool>();
    if (v.is<float>() || v.is<int>() || v.is<double>()) return fabsf(v.as<float>()) > 0.0001f;
    if (!v.is<JsonObject>()) return false;
    JsonObject o = v.as<JsonObject>();
    const char* type = o["type"] | "";
    if (!strcmp(type, "bool")) return o["value"] | false;
    if (!strcmp(type, "btn_pressed")) return buttonOf(*ctx.in, o["btn"] | "");
    if (!strcmp(type, "atom_pressed")) return ctx.in->atomPressed;
    if (!strcmp(type, "pad_connected")) return ctx.in->padConnected;
    if (!strcmp(type, "not")) return !truthOf(ctx, o["value"]);
    if (!strcmp(type, "logic")) {
        bool a = truthOf(ctx, o["a"]);
        bool b = truthOf(ctx, o["b"]);
        return !strcmp(o["op"] | "and", "or") ? (a || b) : (a && b);
    }
    if (!strcmp(type, "compare")) {
        float a = numOf(ctx, o["a"]);
        float b = numOf(ctx, o["b"]);
        const char* op = o["op"] | "=";
        if (!strcmp(op, "<")) return a < b;
        if (!strcmp(op, ">")) return a > b;
        return fabsf(a - b) < 0.5f;
    }
    return fabsf(numOf(ctx, v)) > 0.0001f;
}

void runActions(EvalCtx& ctx, JsonArray actions);

void runActions(EvalCtx& ctx, JsonArray actions) {
    if (actions.isNull()) return;
    for (JsonObject action : actions) {
        const char* type = action["type"] | "";
        if (!strcmp(type, "motor")) {
            queueMotor(*ctx.rt, action["channel"] | 1, (int)lroundf(numOf(ctx, action["speed"])));
        } else if (!strcmp(type, "servo")) {
            applyServo(ctx, action["channel"] | 1, (int)lroundf(numOf(ctx, action["angle"])));
        } else if (!strcmp(type, "matrix")) {
            drawIcon(ctx, action["icon"] | "SMILE", action["color"] | "GREEN");
        } else if (!strcmp(type, "if")) {
            if (truthOf(ctx, action["condition"])) runActions(ctx, action["then"].as<JsonArray>());
        } else if (!strcmp(type, "if_else")) {
            if (truthOf(ctx, action["condition"])) runActions(ctx, action["then"].as<JsonArray>());
            else runActions(ctx, action["else"].as<JsonArray>());
        } else if (!strcmp(type, "var_set")) {
            setVar(*ctx.rt, action["name"] | "", numOf(ctx, action["value"]));
        } else if (!strcmp(type, "var_change")) {
            const char* name = action["name"] | "";
            setVar(*ctx.rt, name, getVar(*ctx.rt, name) + numOf(ctx, action["delta"]));
        }
    }
}

void resetOutputCache(ProgramRuntime& rt) {
    for (int i = 0; i < 4; i++) rt.sentServo[i] = -999;
    rt.sentMotor[0] = rt.sentMotor[1] = -999;
}

}  // namespace

ProgramRuntime::ProgramRuntime() {
    memset(vars, 0, sizeof(vars));
    frameMotor[0] = frameMotor[1] = 0;
    frameMotorSet[0] = frameMotorSet[1] = false;
    lastMotorLog[0] = lastMotorLog[1] = 0;
    resetOutputCache(*this);
    matrixDirty = true;
    programUsesImu = false;
    lastIcon[0] = '\0';
    lastColor[0] = '\0';
}

void runtimeStopMotors(ProgramRuntime& rt, RuntimeHooks hooks) {
    EvalCtx ctx{&rt, nullptr, hooks};
    applyMotor(ctx, 1, 0);
    applyMotor(ctx, 2, 0);
}

void runtimeActivateLoadedProgram(ProgramRuntime& rt, bool usesImu, RuntimeHooks hooks) {
    memset(rt.vars, 0, sizeof(rt.vars));
    resetOutputCache(rt);
    runtimeStopMotors(rt, hooks);
    rt.programUsesImu = usesImu;
}

bool runtimeLoad(ProgramRuntime& rt, const char* text, RuntimeHooks hooks, const char** errorOut) {
    JsonDocument next;
    DeserializationError err = deserializeJson(next, text ? text : "");
    if (err || !next["loops"].is<JsonArray>()) {
        if (errorOut) *errorOut = err.c_str();
        return false;
    }
    rt.program = std::move(next);
    bool usesImu = text && (strstr(text, "\"tilt\"") || strstr(text, "\"gyro\""));
    runtimeActivateLoadedProgram(rt, usesImu, hooks);
    return true;
}

void runtimeRunFrame(ProgramRuntime& rt, const RobotInput& in, RuntimeHooks hooks) {
    rt.frameMotorSet[0] = false;
    rt.frameMotorSet[1] = false;
    EvalCtx ctx{&rt, &in, hooks};
    JsonArray loops = rt.program["loops"].as<JsonArray>();
    for (JsonObject loop : loops) {
        JsonVariant cond = loop["while"];
        if (cond.isNull() || truthOf(ctx, cond)) runActions(ctx, loop["actions"].as<JsonArray>());
    }
    for (int i = 0; i < 2; i++) {
        int speed = rt.frameMotorSet[i] ? rt.frameMotor[i] : 0;
        applyMotor(ctx, i + 1, speed);
        rt.lastMotorLog[i] = speed;
    }
}

float runtimeGetVar(const ProgramRuntime& rt, const char* name) {
    return getVar(rt, name);
}

void runtimeShellButtons(bool nintendoLayout, const PadRaw& raw, bool out[RUNTIME_BUTTONS]) {
    out[0] = nintendoLayout ? raw.b : raw.a;
    out[1] = nintendoLayout ? raw.a : raw.b;
    out[2] = nintendoLayout ? raw.y : raw.x;
    out[3] = nintendoLayout ? raw.x : raw.y;
    out[4] = raw.l1;
    out[5] = raw.r1;
    out[6] = raw.l2;
    out[7] = raw.r2;
    out[8] = raw.up;
    out[9] = raw.down;
    out[10] = raw.left;
    out[11] = raw.right;
}

void runtimeIdentityButtonMap(uint8_t map[RUNTIME_BUTTONS]) {
    for (int i = 0; i < RUNTIME_BUTTONS; i++) map[i] = (uint8_t)i;
}

bool runtimeValidButtonMap(const uint8_t map[RUNTIME_BUTTONS]) {
    uint16_t seen = 0;
    for (int i = 0; i < RUNTIME_BUTTONS; i++) {
        if (map[i] >= RUNTIME_BUTTONS) return false;
        uint16_t bit = (uint16_t)(1u << map[i]);
        if (seen & bit) return false;
        seen |= bit;
    }
    return seen == (uint16_t)((1u << RUNTIME_BUTTONS) - 1u);
}

bool runtimeIsIdentityButtonMap(const uint8_t map[RUNTIME_BUTTONS]) {
    for (int i = 0; i < RUNTIME_BUTTONS; i++) {
        if (map[i] != (uint8_t)i) return false;
    }
    return true;
}

void runtimeApplyButtonMap(const bool base[RUNTIME_BUTTONS],
                           const uint8_t map[RUNTIME_BUTTONS],
                           bool out[RUNTIME_BUTTONS]) {
    if (!runtimeValidButtonMap(map)) {
        for (int i = 0; i < RUNTIME_BUTTONS; i++) out[i] = base[i];
        return;
    }
    bool mapped[RUNTIME_BUTTONS] = {};
    for (int i = 0; i < RUNTIME_BUTTONS; i++) {
        if (base[i]) mapped[map[i]] = true;
    }
    for (int i = 0; i < RUNTIME_BUTTONS; i++) out[i] = mapped[i];
}

const char* runtimeButtonName(int index) {
    if (index < 0 || index >= RUNTIME_BUTTONS) return "?";
    return BTN_NAMES[index];
}
