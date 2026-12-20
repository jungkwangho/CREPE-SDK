# ESP-IDF includes this file in the project before any component's
# CMakeLists.txt: it gives main/CMakeLists.txt crepe_bind().
idf_build_set_property(CREPE_DIR "${CMAKE_CURRENT_LIST_DIR}")

# the network link (docs/protocol.md 12): a project with a key file
# (`crepe key new`) builds everything with CREPE_NET=1, and crepe bind
# writes the key into crepe_key.c beside the tables.  Without one,
# crepe_start_tcp() fails the build (crepe.h).  A key added or removed
# later takes a configure (idf.py reconfigure, or a clean build).
if(EXISTS "${CMAKE_SOURCE_DIR}/crepe.key")
    idf_build_set_property(COMPILE_DEFINITIONS "CREPE_NET=1" APPEND)
    idf_build_set_property(CREPE_NET 1)
endif()

# crepe_bind(): call it in the CMakeLists.txt of the component whose
# functions the shell calls (main/), after idf_component_register.
#
# Before that component compiles, idf/crepe_bind.py runs `crepe bind` on its
# folder: rpc_table.c (and rpc_table_cpp.cpp) there, rpc_manifest.json in the
# folder above (the project).  It runs again when a source or header of the
# folder, the project's include/ or sdkconfig changes.  The tables are added
# to the component once, whether or not its SRC_DIRS already found them.
function(crepe_bind)
    # once the project has made its executable: the build ID after the link
    # (cmake_language(DEFER) is CMake 3.19+; ESP-IDF 5.x accepts 3.16: then
    # no build ID - the board says "unknown" - rather than a failed configure)
    get_property(deferred GLOBAL PROPERTY CREPE_BUILD_ID_DEFERRED)
    if(NOT deferred)
        set_property(GLOBAL PROPERTY CREPE_BUILD_ID_DEFERRED TRUE)
        if(CMAKE_VERSION VERSION_LESS 3.19)
            message(STATUS "crepe: CMake ${CMAKE_VERSION} is older than 3.19: no build ID in the firmware")
        else()
            cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _crepe_build_id)
        endif()
    endif()
    idf_build_get_property(crepe_dir CREPE_DIR)
    idf_build_get_property(python PYTHON)
    idf_build_get_property(build_dir BUILD_DIR)
    set(src_dir "${CMAKE_CURRENT_SOURCE_DIR}")
    get_filename_component(project "${src_dir}" DIRECTORY)
    get_filename_component(src_name "${src_dir}" NAME)
    set(table "${src_dir}/rpc_table.c")
    set(table_cpp "${src_dir}/rpc_table_cpp.cpp")
    set(key_src "${src_dir}/crepe_key.c")
    idf_build_get_property(net CREPE_NET)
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
    # with a key: the key's source, written by the bind step (a stand-in
    # that holds no key until then; the link needs crepe_net_psk)
    if(net AND NOT EXISTS "${key_src}")
        file(WRITE "${key_src}" "/* written by crepe bind at build time */\n")
        file(REMOVE "${stamp}")
    endif()
    if(NOT EXISTS "${table_cpp}")
        file(WRITE "${table_cpp}" "/* CREPE (components/crepe/idf/crepe_bind.py): no C++ functions to bind; crepe bind writes the C++ table here when there are */\n")
        file(REMOVE "${stamp}")
    endif()
    # CONFIGURE_DEPENDS: a file added or removed later is seen at the next build
    file(GLOB_RECURSE inputs CONFIGURE_DEPENDS
        "${src_dir}/*.c" "${src_dir}/*.cpp" "${src_dir}/*.cc" "${src_dir}/*.cxx"
        "${src_dir}/*.h" "${src_dir}/*.hpp" "${src_dir}/*.hh" "${src_dir}/*.hxx"
        "${project}/include/*.h" "${project}/include/*.hpp")
    list(REMOVE_ITEM inputs "${table}" "${table_cpp}" "${key_src}")
    if(net)
        list(APPEND inputs "${project}/crepe.key")
    endif()
    # a new crepe (the extension passes its own) or other build flags bind again (review #9 L8)
    list(APPEND inputs "${build_dir}/compile_commands.json")
    if(DEFINED ENV{CREPE_BIN} AND EXISTS "$ENV{CREPE_BIN}")
        list(APPEND inputs "$ENV{CREPE_BIN}")
    endif()

    # a stamp, not the tables, is the output: crepe leaves a table it would
    # not change untouched, which would make the step run at every build
    set(made "${table}" "${table_cpp}" "${project}/rpc_manifest.json")
    if(net)
        list(APPEND made "${key_src}")
    endif()
    add_custom_command(OUTPUT "${stamp}"
        BYPRODUCTS ${made}
        COMMAND "${python}" "${crepe_dir}/idf/crepe_bind.py"
            --project "${project}" --src "${src_name}"
            --compile-commands "${build_dir}/compile_commands.json" --stamp "${stamp}"
        DEPENDS ${inputs} "${crepe_dir}/idf/crepe_bind.py" "${build_dir}/config/sdkconfig.h"
        COMMENT "crepe bind (${src_name}/)"
        VERBATIM)
    # the component waits for the step (a byproduct alone does not make the
    # build run it: user test, the first build found no rpc_table.c)
    add_custom_target(${COMPONENT_NAME}_crepe_bind DEPENDS "${stamp}")
    add_dependencies(${COMPONENT_LIB} ${COMPONENT_NAME}_crepe_bind)

    # the table sits in this component's archive and only the runtime (linked
    # after it) refers to it: the linker would leave it out (user test:
    # undefined RPC_TABLE).  -u keeps it, and with it the functions it calls.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u RPC_TABLE")

    get_target_property(srcs ${COMPONENT_LIB} SOURCES)
    list(FILTER srcs EXCLUDE REGEX "(^|/)(rpc_table(_cpp)?\\.(c|cpp)|crepe_key\\.c)$")
    if(net)
        # only the runtime refers to the key, as to the table
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u crepe_net_psk")
        set_property(TARGET ${COMPONENT_LIB} PROPERTY SOURCES ${srcs} "${table}" "${table_cpp}" "${key_src}")
    else()
        set_property(TARGET ${COMPONENT_LIB} PROPERTY SOURCES ${srcs} "${table}" "${table_cpp}")
    endif()
endfunction()

# The board sends crepe_build_id in HELLO; crepe writes a hash of the image
# there after the link, before esptool makes the .bin from the ELF.  Runs in
# the project's top directory (where the executable target is), at its end.
function(_crepe_build_id)
    idf_build_get_property(elf EXECUTABLE)
    if(NOT elf OR NOT TARGET "${elf}")
        return()
    endif()
    idf_build_get_property(crepe_dir CREPE_DIR)
    idf_build_get_property(python PYTHON)
    add_custom_command(TARGET "${elf}" POST_BUILD
        COMMAND "${python}" "${crepe_dir}/idf/crepe_bind.py"
            --project "${CMAKE_SOURCE_DIR}" --build-id "$<TARGET_FILE:${elf}>"
        COMMENT "crepe build-id"
        VERBATIM)
endfunction()
