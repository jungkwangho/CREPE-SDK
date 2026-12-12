# ESP-IDF (no PlatformIO) + CREPE: any ESP chip ESP-IDF supports.  The
# example's LED pin follows the chip (main/Kconfig.projbuild; idf.py
# menuconfig, "CREPE example" to change it).
#
#   idf.py set-target esp32c3        once, or when the board changes
#   idf.py build flash               build (crepe bind included) and flash
#   crepe shell --serial <port> --manifest rpc_manifest.json
#
# The runtime is components/crepe/ (the CREPE extension copies it there);
# main/CMakeLists.txt calls crepe_bind().
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_idf)
