set(srcs
    "ble_protocol.cpp"
    "ble_studio.cpp"
    "bp32_entry.c"
    "main.cpp"
    "runtime.cpp"
    "sk6812_matrix.cpp"
)

idf_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "." "../include"
    REQUIRES "bluepad32" "bluepad32_arduino" "framework-arduinoespressif32" "btstack"
)
