// SPDX-License-Identifier: Apache-2.0
// Punkt wejścia ESP-IDF dla BTstack + Bluepad32 v5.0 z Arduino taskiem (setup/loop).

#include "sdkconfig.h"

#include <stddef.h>

#include <btstack_port_esp32.h>
#include <btstack_run_loop.h>
#include <btstack_stdio_esp32.h>

#include <arduino_platform.h>
#include <uni.h>

#if CONFIG_AUTOSTART_ARDUINO
void initBluepad32(void) {
#else
int app_main(void) {
#endif
    btstack_init();

    uni_platform_set_custom(get_arduino_platform());

    uni_init(0, NULL);

    btstack_run_loop_execute();
#if !CONFIG_AUTOSTART_ARDUINO
    return 0;
#endif
}
