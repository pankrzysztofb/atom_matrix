#pragma once

#include <ArduinoJson.h>
#include <stdint.h>

static const int RUNTIME_BUTTONS = 12;
static const int RUNTIME_VAR_SLOTS = 24;
static const int RUNTIME_VAR_NAME = 24;

struct PadRaw {
    bool a, b, x, y;
    bool l1, r1, l2, r2;
    bool up, down, left, right;
};

// Wejście jednej klatki. Osi gałek są surowe, bez martwej strefy.
// Przyciski to już stabilny stan z nazwami na obudowie (A po zamianie trybu S).
struct RobotInput {
    bool padConnected;
    int axis[4];
    bool button[RUNTIME_BUTTONS];
    bool atomPressed;
    bool imuOk;
    float tilt[3];
    float gyro[3];
    float tickSec;
};

struct RuntimeHooks {
    void (*writeMotion)(void* ctx, uint8_t reg, uint8_t value);
    void (*clearMatrix)(void* ctx);
    void (*setPixel)(void* ctx, int index, uint8_t r, uint8_t g, uint8_t b);
    void* ctx;
};

struct VarSlot {
    char name[RUNTIME_VAR_NAME];
    float value;
    bool used;
};

struct ProgramRuntime {
    JsonDocument program;
    VarSlot vars[RUNTIME_VAR_SLOTS];
    int frameMotor[2];
    bool frameMotorSet[2];
    int lastMotorLog[2];
    int sentServo[4];
    int sentMotor[2];
    bool matrixDirty;
    bool programUsesImu;
    char lastIcon[24];
    char lastColor[16];

    ProgramRuntime();
};

// Zły JSON zostawia poprzedni program. errorOut dostaje tekst z parsera ("Ok", gdy brakuje loops).
bool runtimeLoad(ProgramRuntime& rt, const char* text, RuntimeHooks hooks, const char** errorOut);
void runtimeActivateLoadedProgram(ProgramRuntime& rt, bool usesImu, RuntimeHooks hooks);
void runtimeRunFrame(ProgramRuntime& rt, const RobotInput& in, RuntimeHooks hooks);
void runtimeStopMotors(ProgramRuntime& rt, RuntimeHooks hooks);
float runtimeGetVar(const ProgramRuntime& rt, const char* name);

// Układ S (Switch Pro): A/B i X/Y zamienione względem liter na obudowie Lite 2.
void runtimeShellButtons(bool nintendoLayout, const PadRaw& raw, bool out[RUNTIME_BUTTONS]);
void runtimeIdentityButtonMap(uint8_t map[RUNTIME_BUTTONS]);
bool runtimeValidButtonMap(const uint8_t map[RUNTIME_BUTTONS]);
bool runtimeIsIdentityButtonMap(const uint8_t map[RUNTIME_BUTTONS]);
void runtimeApplyButtonMap(const bool base[RUNTIME_BUTTONS],
                           const uint8_t map[RUNTIME_BUTTONS],
                           bool out[RUNTIME_BUTTONS]);
const char* runtimeButtonName(int index);
