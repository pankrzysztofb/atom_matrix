#include "demo_program.h"
#include "runtime.h"

#include <unity.h>

#include <cstdio>
#include <cstring>

struct FakeBus {
    int motor[2];
    int motorWrites[2];
    int servo[4];
    int servoWrites[4];
    uint8_t r[25];
    uint8_t g[25];
    uint8_t b[25];
    int clears;
};

void fakeWrite(void* ctx, uint8_t reg, uint8_t value) {
    auto* bus = static_cast<FakeBus*>(ctx);
    if (reg < 4) {
        bus->servo[reg] = value;
        bus->servoWrites[reg]++;
        return;
    }
    if (reg == 0x20 || reg == 0x21) {
        bus->motor[reg - 0x20] = (int8_t)value;
        bus->motorWrites[reg - 0x20]++;
    }
}

void fakeClear(void* ctx) {
    auto* bus = static_cast<FakeBus*>(ctx);
    bus->clears++;
    memset(bus->r, 0, sizeof(bus->r));
    memset(bus->g, 0, sizeof(bus->g));
    memset(bus->b, 0, sizeof(bus->b));
}

void fakePixel(void* ctx, int index, uint8_t r, uint8_t g, uint8_t b) {
    auto* bus = static_cast<FakeBus*>(ctx);
    if (index < 0 || index >= 25) return;
    bus->r[index] = r;
    bus->g[index] = g;
    bus->b[index] = b;
}

struct World {
    ProgramRuntime rt;
    FakeBus bus;
    RuntimeHooks hooks;
    RobotInput in;

    World() {
        memset(&bus, 0, sizeof(bus));
        hooks.writeMotion = fakeWrite;
        hooks.clearMatrix = fakeClear;
        hooks.setPixel = fakePixel;
        hooks.ctx = &bus;
        memset(&in, 0, sizeof(in));
        in.tickSec = 0.01f;
    }
};

bool load(World& w, const char* json, const char** err = nullptr) {
    const char* local = nullptr;
    bool ok = runtimeLoad(w.rt, json, w.hooks, &local);
    if (err) *err = local;
    return ok;
}

void frame(World& w) {
    runtimeRunFrame(w.rt, w.in, w.hooks);
}

bool pixel(const FakeBus& bus, int i, int r, int g, int b) {
    return bus.r[i] == r && bus.g[i] == g && bus.b[i] == b;
}

void setUp() {}
void tearDown() {}

void test_demo_dot_until_atom_button() {
    World w;
    TEST_ASSERT_TRUE(load(w, DEMO_JSON));
    TEST_ASSERT_FALSE(w.rt.programUsesImu);
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 12, 0, 220, 40));
    TEST_ASSERT_TRUE(pixel(w.bus, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(1, w.bus.clears);

    w.rt.matrixDirty = false;
    int clears = w.bus.clears;
    frame(w);
    TEST_ASSERT_EQUAL_INT(clears, w.bus.clears);

    w.in.atomPressed = true;
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 1, 255, 0, 0));
    TEST_ASSERT_TRUE(pixel(w.bus, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(clears + 1, w.bus.clears);
}

void test_bad_json_keeps_running_program() {
    World w;
    TEST_ASSERT_TRUE(load(w, DEMO_JSON));
    const char* err = nullptr;
    TEST_ASSERT_FALSE(load(w, "{", &err));
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_FALSE(load(w, "{\"loops\":1}", &err));
    TEST_ASSERT_EQUAL_STRING("Ok", err);
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 12, 0, 220, 40));
}

void test_axis_has_no_deadzone_and_aliases() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":{\"type\":\"axis\",\"axis\":\"LY\"}},"
        "{\"type\":\"motor\",\"channel\":2,\"speed\":{\"type\":\"axis\",\"axis\":\"LX\"}}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    w.in.padConnected = true;
    w.in.axis[0] = 10;
    w.in.axis[1] = -48;
    frame(w);
    TEST_ASSERT_EQUAL_INT(-48, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(10, w.bus.motor[1]);
    TEST_ASSERT_EQUAL_INT(-48, w.rt.lastMotorLog[0]);

    w.in.padConnected = false;
    w.in.axis[0] = 400;
    w.in.axis[1] = 400;
    frame(w);
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[1]);
}

void test_map_endpoints_and_flat_range() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":{\"type\":\"map\","
        "\"value\":{\"type\":\"axis\",\"axis\":\"L↕\"},\"in\":[-512,511],\"out\":[80,-80]}}]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    w.in.padConnected = true;
    w.in.axis[1] = -512;
    frame(w);
    TEST_ASSERT_EQUAL_INT(80, w.bus.motor[0]);
    w.in.axis[1] = 511;
    frame(w);
    TEST_ASSERT_EQUAL_INT(-80, w.bus.motor[0]);

    const char* flat =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"var_set\",\"name\":\"m\",\"value\":{\"type\":\"map\",\"value\":3,"
        "\"in\":[5,5],\"out\":[7,9]}}]}]}";
    TEST_ASSERT_TRUE(load(w, flat));
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 7.0f, runtimeGetVar(w.rt, "m"));
}

void test_motor_stops_without_command_and_cache_skips_repeat() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":40}]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(1, w.bus.motorWrites[0]);
    frame(w);
    TEST_ASSERT_EQUAL_INT(40, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(2, w.bus.motorWrites[0]);
    int writes = w.bus.motorWrites[0];
    frame(w);
    TEST_ASSERT_EQUAL_INT(writes, w.bus.motorWrites[0]);

    const char* idle = "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":[]}]}";
    TEST_ASSERT_TRUE(load(w, idle));
    frame(w);
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(0, w.rt.lastMotorLog[0]);
}

void test_motor_clamp_and_ignored_channel() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":400},"
        "{\"type\":\"motor\",\"channel\":2,\"speed\":-400},"
        "{\"type\":\"motor\",\"channel\":3,\"speed\":50}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    frame(w);
    TEST_ASSERT_EQUAL_INT(127, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(-127, w.bus.motor[1]);
}

void test_later_loop_wins_and_false_while_skips() {
    const char* json =
        "{\"loops\":["
        "{\"while\":{\"type\":\"bool\",\"value\":false},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":100}]},"
        "{\"actions\":[{\"type\":\"motor\",\"channel\":1,\"speed\":7}]},"
        "{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":2,\"speed\":15},"
        "{\"type\":\"motor\",\"channel\":2,\"speed\":4}]}"
        "]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    frame(w);
    TEST_ASSERT_EQUAL_INT(7, w.bus.motor[0]);
    TEST_ASSERT_EQUAL_INT(4, w.bus.motor[1]);
}

void test_servo_clamp_hold_and_repeat_skip() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"servo\",\"channel\":0,\"angle\":200},"
        "{\"type\":\"servo\",\"channel\":9,\"angle\":-10}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    frame(w);
    TEST_ASSERT_EQUAL_INT(180, w.bus.servo[0]);
    TEST_ASSERT_EQUAL_INT(0, w.bus.servo[3]);
    TEST_ASSERT_EQUAL_INT(1, w.bus.servoWrites[0]);
    int writes = w.bus.servoWrites[0];
    frame(w);
    TEST_ASSERT_EQUAL_INT(writes, w.bus.servoWrites[0]);
    TEST_ASSERT_EQUAL_INT(180, w.rt.sentServo[0]);

    const char* next =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"servo\",\"channel\":1,\"angle\":10}]}]}";
    TEST_ASSERT_TRUE(load(w, next));
    frame(w);
    TEST_ASSERT_EQUAL_INT(10, w.bus.servo[0]);
    TEST_ASSERT_EQUAL_INT(writes + 1, w.bus.servoWrites[0]);
}

void test_servo_holds_when_frame_does_not_mention_it() {
    const char* move =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"servo\",\"channel\":2,\"angle\":33}]}]}";
    const char* motors =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"motor\",\"channel\":1,\"speed\":5}]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, move));
    frame(w);
    int writes = w.bus.servoWrites[1];
    TEST_ASSERT_TRUE(load(w, motors));
    frame(w);
    TEST_ASSERT_EQUAL_INT(writes, w.bus.servoWrites[1]);
    TEST_ASSERT_EQUAL_INT(5, w.bus.motor[0]);
}

void test_buttons_logic_and_shell_layout() {
    bool out[RUNTIME_BUTTONS];
    PadRaw raw{};
    raw.a = true;
    raw.x = true;
    raw.up = true;
    runtimeShellButtons(false, raw, out);
    TEST_ASSERT_TRUE(out[0]);
    TEST_ASSERT_FALSE(out[1]);
    TEST_ASSERT_TRUE(out[2]);
    TEST_ASSERT_TRUE(out[8]);
    runtimeShellButtons(true, raw, out);
    TEST_ASSERT_FALSE(out[0]);
    TEST_ASSERT_TRUE(out[1]);
    TEST_ASSERT_FALSE(out[2]);
    TEST_ASSERT_TRUE(out[3]);
    TEST_ASSERT_TRUE(out[8]);
    TEST_ASSERT_EQUAL_STRING("A", runtimeButtonName(0));
    TEST_ASSERT_EQUAL_STRING("RIGHT", runtimeButtonName(11));

    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"pad_connected\"},\"actions\":["
        "{\"type\":\"if_else\",\"condition\":{\"type\":\"logic\",\"op\":\"or\","
        "\"a\":{\"type\":\"btn_pressed\",\"btn\":\"A\"},"
        "\"b\":{\"type\":\"not\",\"value\":{\"type\":\"btn_pressed\",\"btn\":\"B\"}}},"
        "\"then\":[{\"type\":\"motor\",\"channel\":1,\"speed\":5}],"
        "\"else\":[{\"type\":\"motor\",\"channel\":1,\"speed\":9}]}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    w.in.button[0] = true;
    frame(w);
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[0]);
    w.in.padConnected = true;
    frame(w);
    TEST_ASSERT_EQUAL_INT(5, w.bus.motor[0]);
}

void test_compare_arith_and_var_memory() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"var_set\",\"name\":\"s\",\"value\":{\"type\":\"arith\",\"op\":\"-\",\"a\":7,\"b\":2}},"
        "{\"type\":\"var_set\",\"name\":\"p\",\"value\":{\"type\":\"arith\",\"op\":\"*\",\"a\":3,\"b\":4}},"
        "{\"type\":\"var_set\",\"name\":\"d\",\"value\":{\"type\":\"arith\",\"op\":\"/\",\"a\":8,\"b\":0}},"
        "{\"type\":\"var_set\",\"name\":\"eq\",\"value\":{\"type\":\"compare\",\"op\":\"=\",\"a\":10,\"b\":10.4}},"
        "{\"type\":\"var_set\",\"name\":\"far\",\"value\":{\"type\":\"compare\",\"op\":\"=\",\"a\":10,\"b\":10.5}},"
        "{\"type\":\"var_change\",\"name\":\"n\",\"delta\":3}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 5.0f, runtimeGetVar(w.rt, "s"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 12.0f, runtimeGetVar(w.rt, "p"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "d"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, runtimeGetVar(w.rt, "eq"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "far"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 3.0f, runtimeGetVar(w.rt, "n"));
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 6.0f, runtimeGetVar(w.rt, "n"));

    const char* reload = "{\"loops\":[]}";
    TEST_ASSERT_TRUE(load(w, reload));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "n"));
}

void test_var_slot_cap_ignores_empty_name() {
    char json[4096];
    int n = snprintf(json, sizeof(json),
                     "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
                     "{\"type\":\"var_set\",\"name\":\"\",\"value\":5}");
    for (int i = 0; i < 24; i++) {
        n += snprintf(json + n, sizeof(json) - (size_t)n,
                      ",{\"type\":\"var_set\",\"name\":\"v%d\",\"value\":%d}", i, i + 1);
    }
    snprintf(json + n, sizeof(json) - (size_t)n, ",{\"type\":\"var_set\",\"name\":\"v24\",\"value\":99}]}]}");
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, runtimeGetVar(w.rt, "v0"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 24.0f, runtimeGetVar(w.rt, "v23"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "v24"));
}

void test_imu_tick_and_program_flag() {
    const char* json =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"var_set\",\"name\":\"ty\",\"value\":{\"type\":\"tilt\"}},"
        "{\"type\":\"var_set\",\"name\":\"tx\",\"value\":{\"type\":\"tilt\",\"axis\":\"X\"}},"
        "{\"type\":\"var_set\",\"name\":\"g\",\"value\":{\"type\":\"gyro\",\"axis\":\"Z\"}},"
        "{\"type\":\"var_set\",\"name\":\"dt\",\"value\":{\"type\":\"tick\"}}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, json));
    TEST_ASSERT_TRUE(w.rt.programUsesImu);
    w.in.imuOk = false;
    w.in.tilt[0] = 9;
    w.in.tilt[1] = 4;
    w.in.gyro[2] = 30;
    w.in.tickSec = 0.02f;
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "ty"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.02f, runtimeGetVar(w.rt, "dt"));

    w.in.imuOk = true;
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 4.0f, runtimeGetVar(w.rt, "ty"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 9.0f, runtimeGetVar(w.rt, "tx"));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 30.0f, runtimeGetVar(w.rt, "g"));

    const char* err = nullptr;
    TEST_ASSERT_FALSE(load(w, "nope", &err));
    TEST_ASSERT_TRUE(w.rt.programUsesImu);
}

void test_matrix_chicken_unknown_and_smile_default() {
    const char* chicken =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"matrix\",\"icon\":\"CHICKEN\",\"color\":\"RED\"}]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, chicken));
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 2, 255, 190, 0));
    TEST_ASSERT_TRUE(pixel(w.bus, 14, 255, 90, 0));
    TEST_ASSERT_TRUE(pixel(w.bus, 0, 0, 0, 0));
    TEST_ASSERT_TRUE(pixel(w.bus, 20, 255, 90, 0));

    const char* nope =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"matrix\",\"icon\":\"NOPE\",\"color\":\"PINK\"}]}]}";
    TEST_ASSERT_TRUE(load(w, nope));
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 2, 0, 0, 0));
    TEST_ASSERT_TRUE(pixel(w.bus, 12, 0, 0, 0));

    const char* smile =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"matrix\"}]}]}";
    TEST_ASSERT_TRUE(load(w, smile));
    frame(w);
    TEST_ASSERT_TRUE(pixel(w.bus, 1, 0, 220, 40));
    TEST_ASSERT_TRUE(pixel(w.bus, 2, 0, 0, 0));
}

void test_activate_streamed_program_resets_vars_and_cache() {
    const char* initial =
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"var_set\",\"name\":\"x\",\"value\":42},"
        "{\"type\":\"servo\",\"channel\":1,\"angle\":90},"
        "{\"type\":\"motor\",\"channel\":1,\"speed\":50}"
        "]}]}";
    World w;
    TEST_ASSERT_TRUE(load(w, initial));
    frame(w);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 42.0f, runtimeGetVar(w.rt, "x"));
    TEST_ASSERT_EQUAL_INT(90, w.bus.servo[0]);
    TEST_ASSERT_EQUAL_INT(1, w.bus.servoWrites[0]);
    TEST_ASSERT_EQUAL_INT(50, w.bus.motor[0]);

    w.rt.program.clear();
    DeserializationError err = deserializeJson(
        w.rt.program,
        "{\"loops\":[{\"while\":{\"type\":\"bool\",\"value\":true},\"actions\":["
        "{\"type\":\"servo\",\"channel\":1,\"angle\":90}]}]}");
    TEST_ASSERT_FALSE(err);
    runtimeActivateLoadedProgram(w.rt, true, w.hooks);

    TEST_ASSERT_TRUE(w.rt.programUsesImu);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, runtimeGetVar(w.rt, "x"));
    TEST_ASSERT_EQUAL_INT(0, w.bus.motor[0]);

    frame(w);
    TEST_ASSERT_EQUAL_INT(2, w.bus.servoWrites[0]);
}

void test_button_remap_validation_and_apply() {
    uint8_t map[RUNTIME_BUTTONS];
    runtimeIdentityButtonMap(map);
    TEST_ASSERT_TRUE(runtimeValidButtonMap(map));
    TEST_ASSERT_TRUE(runtimeIsIdentityButtonMap(map));

    // Zamiana A<->B, X<->Y oraz L1<->R1 (przypadek 8BitDo w układzie Switch + własna zamiana).
    map[0] = 1;
    map[1] = 0;
    map[2] = 3;
    map[3] = 2;
    map[4] = 5;
    map[5] = 4;
    TEST_ASSERT_TRUE(runtimeValidButtonMap(map));
    TEST_ASSERT_FALSE(runtimeIsIdentityButtonMap(map));

    bool base[RUNTIME_BUTTONS] = {};
    bool out[RUNTIME_BUTTONS] = {};
    base[1] = true;  // fizyczny slot B -> logiczny A
    base[3] = true;  // fizyczny slot Y -> logiczny X
    base[4] = true;  // fizyczny slot L1 -> logiczny R1
    base[8] = true;  // UP bez zmian
    runtimeApplyButtonMap(base, map, out);
    TEST_ASSERT_TRUE(out[0]);
    TEST_ASSERT_FALSE(out[1]);
    TEST_ASSERT_TRUE(out[2]);
    TEST_ASSERT_FALSE(out[3]);
    TEST_ASSERT_FALSE(out[4]);
    TEST_ASSERT_TRUE(out[5]);
    TEST_ASSERT_TRUE(out[8]);

    // Wywołanie w miejscu (base == out) też jest bezpieczne.
    runtimeApplyButtonMap(base, map, base);
    TEST_ASSERT_TRUE(base[0]);
    TEST_ASSERT_FALSE(base[1]);
    TEST_ASSERT_TRUE(base[2]);
    TEST_ASSERT_TRUE(base[5]);

    // Błędna mapa (duplikat albo spoza zakresu) -> bezpieczny fallback do tożsamości.
    uint8_t dup[RUNTIME_BUTTONS] = {0, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    uint8_t oor[RUNTIME_BUTTONS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 99};
    TEST_ASSERT_FALSE(runtimeValidButtonMap(dup));
    TEST_ASSERT_FALSE(runtimeValidButtonMap(oor));

    bool rawIn[RUNTIME_BUTTONS] = {};
    rawIn[1] = true;
    runtimeApplyButtonMap(rawIn, dup, out);
    TEST_ASSERT_FALSE(out[0]);
    TEST_ASSERT_TRUE(out[1]);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_demo_dot_until_atom_button);
    RUN_TEST(test_bad_json_keeps_running_program);
    RUN_TEST(test_axis_has_no_deadzone_and_aliases);
    RUN_TEST(test_map_endpoints_and_flat_range);
    RUN_TEST(test_motor_stops_without_command_and_cache_skips_repeat);
    RUN_TEST(test_motor_clamp_and_ignored_channel);
    RUN_TEST(test_later_loop_wins_and_false_while_skips);
    RUN_TEST(test_servo_clamp_hold_and_repeat_skip);
    RUN_TEST(test_servo_holds_when_frame_does_not_mention_it);
    RUN_TEST(test_buttons_logic_and_shell_layout);
    RUN_TEST(test_compare_arith_and_var_memory);
    RUN_TEST(test_var_slot_cap_ignores_empty_name);
    RUN_TEST(test_imu_tick_and_program_flag);
    RUN_TEST(test_matrix_chicken_unknown_and_smile_default);
    RUN_TEST(test_activate_streamed_program_resets_vars_and_cache);
    RUN_TEST(test_button_remap_validation_and_apply);
    return UNITY_END();
}
