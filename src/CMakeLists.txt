set(srcs
    "bp32_entry.c"
    "main.cpp"
    "runtime.cpp"
)

idf_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "." "../include"
    REQUIRES "bluepad32" "bluepad32_arduino" "framework-arduinoespressif32" "btstack"
)
