# Zephyr + CREPE: any board Zephyr supports whose link to the PC has a UART
# driver with interrupts (a UART, the ESP32-C3/-S3 USB Serial/JTAG, USB CDC
# ACM: boards/rpi_pico.*, boards/rp2040_zero.*, boards/arduino_uno_r4_minima.*).
#
# Arduino UNO R4 Minima (-b arduino_uno_r4@minima): needs the hal_renesas
# module (west update hal_renesas); the image goes at 0x4000 behind the
# board's DFU bootloader, which stays: F5 uploads build/<board>/zephyr/
# crepe_dfu.bin with dfu-util (the Arduino IDE's "Arduino UNO R4 Boards"
# brings it), entering the bootloader with the 1200-baud touch.  The first
# time, from other firmware, press RESET twice if the touch is not taken.
#
# Pro Micro nRF52840 / nice!nano clones (-b promicro_nrf52840/nrf52840/uf2):
# needs the hal_nordic module (west update hal_nordic); the image goes after
# the SoftDevice the Adafruit UF2 bootloader keeps (0x26000).  F5 sends the
# board to its NICENANO drive with the 1200-baud touch and copies zephyr.uf2
# there; the first time, from other firmware, short RST to GND twice.  The
# chip has BLE (ble.conf below), no Wi-Fi.
#
#   west build -b esp32c3_supermini      build (crepe bind included)
#   west flash
#   crepe shell --serial <port> --manifest rpc_manifest.json
#
# The BLE link (ESP32-C3/-S3, nRF ...): `crepe key new` here, then
#   west build -b esp32c3_supermini -- -DEXTRA_CONF_FILE=ble.conf
#   crepe shell --ble --key crepe.key --manifest rpc_manifest.json
# (ESP32: west blobs fetch hal_espressif; the Bluetooth host needs the
# mbedtls and tf-psa-crypto modules.)
#
# The Wi-Fi link (boards with an ESP32 that has Wi-Fi): F5 in VS Code adds it
# (crepe_links.c joins the network, wifi.conf has the settings), then
#   west build -b esp32c3_supermini -- "-DEXTRA_CONF_FILE=ble.conf;wifi.conf"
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
