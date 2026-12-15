# The CREPE runtime as a Zephyr module (zephyr/module.yml).
#
# Application CMakeLists.txt:
#
#     cmake_minimum_required(VERSION 3.20.0)
#     list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/crepe)
#     find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
#     project(app)
#     target_sources(app PRIVATE src/main.c src/board.c)
#     crepe_bind(app)
#
# prj.conf: CONFIG_CREPE=y.  crepe_bind() runs the Binder (crepe bind) on
# the application's src/ before it compiles; after the link crepe writes the
# build ID into zephyr.elf, before the .bin/.hex/.uf2 are made from it.
if(NOT CONFIG_CREPE)
    function(crepe_bind)
        message(WARNING "crepe_bind(): CONFIG_CREPE is not set (prj.conf: CONFIG_CREPE=y)")
    endfunction()
    return()
endif()

# over USB CDC ACM the PC resets the board through sys_reboot() (not a
# Kconfig select: selecting or implying REBOOT made Zephyr 4.5's Kconfig
# check recurse without end)
if((CONFIG_USBD_CDC_ACM_CLASS OR CONFIG_USB_CDC_ACM) AND NOT CONFIG_REBOOT)
    message(FATAL_ERROR "CREPE: USB CDC ACM is on, and when it is the link the PC resets the board "
        "through sys_reboot() (stopping a call that never returns): add CONFIG_REBOOT=y to prj.conf "
        "(needed even when CREPE uses a UART, since the build cannot tell which link the devicetree picks)")
endif()

get_filename_component(CREPE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set_property(GLOBAL PROPERTY CREPE_DIR "${CREPE_DIR}")

zephyr_library_named(crepe)
file(GLOB crepe_srcs CONFIGURE_DEPENDS "${CREPE_DIR}/src/*.c")
zephyr_library_sources(${crepe_srcs} "${CREPE_DIR}/ports/zephyr/crepe_port_zephyr.c")
zephyr_include_directories("${CREPE_DIR}/src")
# the crash report on Xtensa reads Zephyr's exception frame (its layout
# depends on the CPU's options): the arch's own headers
if(CONFIG_CREPE_CRASH_DUMP AND CONFIG_XTENSA)
    zephyr_library_include_directories("${ZEPHYR_BASE}/arch/xtensa/include")
endif()

# The board sends crepe_build_id in HELLO: written after the link, before
# the post-build steps make the images from the ELF (Zephyr runs
# post_build_patch_elf_commands first).  A warning, never a failed build.
set_property(GLOBAL APPEND PROPERTY post_build_patch_elf_commands
    COMMAND "${PYTHON_EXECUTABLE}" "${CREPE_DIR}/idf/crepe_bind.py"
        --project "${APPLICATION_SOURCE_DIR}"
        --build-id "${ZEPHYR_BINARY_DIR}/${CONFIG_KERNEL_BIN_NAME}.elf")

# Arduino UNO R4: zephyr.bin runs from 0x4000 up to the option-setting
# words at 0x01010018 (16 MB of padding).  crepe_dfu.bin is the image without
# them, for the board's DFU bootloader (dfu-util -a 0), which keeps its own.
if(CONFIG_BOARD_ARDUINO_UNO_R4)
    set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
        COMMAND ${CMAKE_OBJCOPY} -O binary --remove-section=.option_setting*
            ${ZEPHYR_BINARY_DIR}/${CONFIG_KERNEL_BIN_NAME}.elf ${ZEPHYR_BINARY_DIR}/crepe_dfu.bin)
    set_property(GLOBAL APPEND PROPERTY extra_post_build_byproducts ${ZEPHYR_BINARY_DIR}/crepe_dfu.bin)
    # the crash record above the RAM the bootloader uses (crepe_r4.ld)
    if(CONFIG_CREPE_CRASH_DUMP)
        zephyr_linker_sources(SECTIONS "${CMAKE_CURRENT_LIST_DIR}/crepe_r4.ld")
    endif()
endif()

# crepe_bind(<target> [SRC <folder>]): the Binder on the application's
# folder (src/ by default): rpc_table.c there, rpc_manifest.json in the
# application folder.  It runs again when a source or header of the folder,
# the application's include/ or the configuration changes.
function(crepe_bind target)
    cmake_parse_arguments(CB "" "SRC" "" ${ARGN})
    if(NOT CB_SRC)
        set(CB_SRC src)
    endif()
    get_property(crepe_dir GLOBAL PROPERTY CREPE_DIR)
    set(project "${APPLICATION_SOURCE_DIR}")
    set(src_dir "${project}/${CB_SRC}")
    set(table "${src_dir}/rpc_table.c")
    set(table_cpp "${src_dir}/rpc_table_cpp.cpp")
    set(stamp "${CMAKE_CURRENT_BINARY_DIR}/crepe_bind.stamp")
    # the tables exist from the first configure: the glob below would else
    # see them appear after the first build and configure everything again
    # at the next one (user test: 8 minutes on Zephyr).  A stand-in written
    # here also removes the stamp, so the next build binds even in a tree
    # built before (a table deleted by hand, review #23 M1); the C++ one has
    # crepe_bind.py's own text, kept when there is no C++ to bind (L1)
    if(NOT EXISTS "${table}")
        file(WRITE "${table}" "/* written by crepe bind at build time */\n")
        file(REMOVE "${stamp}")
    endif()
    if(NOT EXISTS "${table_cpp}")
        file(WRITE "${table_cpp}" "/* CREPE (components/crepe/idf/crepe_bind.py): no C++ functions to bind; crepe bind writes the C++ table here when there are */\n")
        file(REMOVE "${stamp}")
    endif()
    file(GLOB_RECURSE inputs CONFIGURE_DEPENDS
        "${src_dir}/*.c" "${src_dir}/*.cpp" "${src_dir}/*.cc" "${src_dir}/*.cxx"
        "${src_dir}/*.h" "${src_dir}/*.hpp" "${src_dir}/*.hh" "${src_dir}/*.hxx"
        "${project}/include/*.h" "${project}/include/*.hpp")
    list(REMOVE_ITEM inputs "${table}" "${table_cpp}")
    list(APPEND inputs "${CMAKE_BINARY_DIR}/compile_commands.json")
    if(DEFINED ENV{CREPE_BIN} AND EXISTS "$ENV{CREPE_BIN}")
        list(APPEND inputs "$ENV{CREPE_BIN}")
    endif()
    # a stamp, not the tables, is the output: crepe leaves a table it would
    # not change untouched, which would make the step run at every build
    add_custom_command(OUTPUT "${stamp}"
        BYPRODUCTS "${table}" "${table_cpp}" "${project}/rpc_manifest.json"
        COMMAND "${PYTHON_EXECUTABLE}" "${crepe_dir}/idf/crepe_bind.py"
            --project "${project}" --src "${CB_SRC}"
            --compile-commands "${CMAKE_BINARY_DIR}/compile_commands.json" --stamp "${stamp}"
        DEPENDS ${inputs} "${crepe_dir}/idf/crepe_bind.py"
            "${AUTOCONF_H}"
        COMMENT "crepe bind (${CB_SRC}/)"
        VERBATIM)
    add_custom_target(${target}_crepe_bind DEPENDS "${stamp}")
    add_dependencies(${target} ${target}_crepe_bind)
    get_target_property(srcs ${target} SOURCES)
    if(NOT srcs)
        message(FATAL_ERROR "crepe_bind(${target}): call it after target_sources(${target} ...) (review #12 L5)")
    endif()
    list(FILTER srcs EXCLUDE REGEX "(^|/)rpc_table(_cpp)?\\.(c|cpp)$")
    set_property(TARGET ${target} PROPERTY SOURCES ${srcs} "${table}" "${table_cpp}")
endfunction()
