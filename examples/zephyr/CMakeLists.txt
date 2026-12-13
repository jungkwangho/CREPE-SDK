# Zephyr + CREPE: any board Zephyr supports whose link to the PC has a UART
# driver with interrupts (a UART, the ESP32-C3/-S3 USB Serial/JTAG, USB CDC
# ACM: boards/rpi_pico.*, boards/rp2040_zero.*).
#
#   west build -b esp32c3_supermini      build (crepe bind included)
#   west flash
#   crepe shell --serial <port> --manifest rpc_manifest.json
#
# The runtime is a Zephyr module: crepe/ in the application (the CREPE
# extension copies it there; in the repository, ../../runtime).
cmake_minimum_required(VERSION 3.20.0)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/crepe/zephyr/module.yml")
    list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/crepe")
else()
    list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../runtime")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(crepe_zephyr)

target_sources(app PRIVATE src/main.c src/board.c)
crepe_bind(app)
