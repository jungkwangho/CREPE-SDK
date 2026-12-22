# The runtime as an ESP-IDF component (stage 2: a plain idf.py project).
# The CREPE extension copies this folder to components/crepe/ of the project
# ("Add CREPE to This Project"); main/CMakeLists.txt then needs
#
#     idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES crepe)
#     crepe_bind()
#
# crepe_bind() (project_include.cmake) runs the Binder before main/ compiles.
# PlatformIO builds this folder as a library from library.json and does not
# read this file.  Paths are taken from this file's folder, so a component
# folder elsewhere can include() it (the repository's examples).
# ESP-IDF reads this file first in a CMake script, where CONFIGURE_DEPENDS is
# an error (it stopped every idf.py build)
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB crepe_srcs "${CMAKE_CURRENT_LIST_DIR}/src/*.c")
else()
    file(GLOB crepe_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/src/*.c")
endif()

# ESP-IDF 5.3 and later split "driver" into one component per peripheral.
# IDF_PATH, else the environment's: ESP-IDF reads this file twice, the first
# time only for its requirements, and both runs must agree (review #9 L4)
set(crepe_idf "${IDF_PATH}")
if(NOT crepe_idf)
    set(crepe_idf "$ENV{IDF_PATH}")
endif()
if(EXISTS "${crepe_idf}/components/esp_driver_uart")
    set(crepe_drivers esp_driver_uart esp_driver_usb_serial_jtag)
else()
    set(crepe_drivers driver)
endif()

idf_component_register(
    SRCS ${crepe_srcs} "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_port_espidf.c"
         "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_crash_esp32.c"
         "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_net_lwip.c"
         "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_ble_nimble.c"
         "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_ble_bluedroid.c"
         "${CMAKE_CURRENT_LIST_DIR}/ports/espidf/crepe_mdns.c"
    INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
    # bt: NimBLE's or Bluedroid's headers, used only when the project turns one on
    PRIV_REQUIRES ${crepe_drivers} esp_timer espcoredump esp_app_format lwip bt)

# mDNS (CREPE_TCP_MDNS): the registry's espressif/mdns, when the project has
# it (idf_component.yml); crepe_mdns.c compiles to a log line otherwise
idf_component_optional_requires(PRIVATE espressif__mdns mdns)
