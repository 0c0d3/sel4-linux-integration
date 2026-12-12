#
# Copyright 2026, seL4 Linux Personality Demo
# SPDX-License-Identifier: BSD-2-Clause
#

cmake_minimum_required(VERSION 3.16.0)

project(sel4test-linux-personality C)

file(GLOB deps src/*.c)

list(APPEND deps src/arch/${KernelArch}/arch.c)

add_executable(sel4test-linux-personality EXCLUDE_FROM_ALL ${deps})
target_include_directories(sel4test-linux-personality PRIVATE include)

target_link_libraries(
    sel4test-linux-personality
    PUBLIC
        sel4_autoconf
        muslc
        sel4bench
        sel4
        sel4runtime
        sel4allocman
        sel4vka
        sel4utils
        sel4test
        sel4sync
        utils
        sel4testsupport
        sel4serialserver_tests
    PRIVATE sel4test-driver_Config
)

# Build the embedded Linux/x86_64 static hello binary and generate a C header
# containing its bytes (linux_guest_image.h). The sel4 test compiles that header
# in via #include, so the binary is self-contained.
set(LINUX_GUEST_ASM ${CMAKE_CURRENT_SOURCE_DIR}/src/linux-guest/hello.S)
set(LINUX_GUEST_ELF ${CMAKE_CURRENT_BINARY_DIR}/linux-hello.elf)
set(LINUX_GUEST_BIN ${CMAKE_CURRENT_BINARY_DIR}/linux-hello.bin)
set(LINUX_GUEST_HDR ${CMAKE_CURRENT_BINARY_DIR}/linux_guest_image.h)

# Use the host toolchain for the tiny guest payload (it's just a static ELF).
add_custom_command(
    OUTPUT ${LINUX_GUEST_ELF}
    COMMAND ${CMAKE_C_COMPILER} -nostdlib -static -no-pie -Wl,-e,_start
            -o ${LINUX_GUEST_ELF} ${LINUX_GUEST_ASM}
    DEPENDS ${LINUX_GUEST_ASM}
    COMMENT "Building Linux guest hello (x86_64 static)"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LINUX_GUEST_BIN}
    COMMAND ${CMAKE_OBJCOPY} -O binary ${LINUX_GUEST_ELF} ${LINUX_GUEST_BIN}
    DEPENDS ${LINUX_GUEST_ELF}
    COMMENT "Objcopy linux guest"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LINUX_GUEST_HDR}
    COMMAND ${CMAKE_COMMAND} -E echo "#pragma once" > ${LINUX_GUEST_HDR}
    COMMAND ${CMAKE_COMMAND} -E echo "static const unsigned char linux_guest_elf[] = {" >> ${LINUX_GUEST_HDR}
    COMMAND xxd -i < ${LINUX_GUEST_BIN} >> ${LINUX_GUEST_HDR}
    COMMAND ${CMAKE_COMMAND} -E echo "}\;" >> ${LINUX_GUEST_HDR}
    DEPENDS ${LINUX_GUEST_BIN}
    VERBATIM
)
add_custom_target(linux_guest_image DEPENDS ${LINUX_GUEST_HDR})
add_dependencies(sel4test-linux-personality linux_guest_image)
target_include_directories(sel4test-linux-personality PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

# This image is not intended to run on real hardware.
set_property(TARGET sel4test-linux-personality APPEND_STRING PROPERTY LINK_FLAGS " -Wl,-u_sel4test_tests_register_servers ")

# Include the test app in the main sel4test image if we are the selected test.
list(APPEND sel4test_components sel4test-linux-personality)
set_property(GLOBAL APPEND PROPERTY sel4test_components "$<TARGET_FILE:sel4test-linux-personality>")
