# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: Copyright (C) 2026 The GameCube Broadband Gateway authors
#
# GameCube Broadband Adapter gateway for the Raspberry Pi Pico 2 W / Pico W.
#
#   cmake -B build -G Ninja                       Pico 2 W (default)
#   cmake -B build -G Ninja -DPICO_BOARD=pico_w   Pico W (RP2040)
#   cmake --build build                           -> build/gcbba.uf2
#
# Build options from include/config.h can be overridden as a list, e.g.
#   -DGCBBA_DEFINES="NET_RX_QUEUE=8;EXI_SYS_CLOCK_KHZ=200000"
#
# This is a release build. With the serial console and the bus statistics:
#   cmake -B build-diag -G Ninja -DGCBBA_RELEASE=OFF
#
# Needs the Pico SDK 2.x (PICO_SDK_PATH, or the VS Code "Raspberry Pi Pico"
# extension, which installs everything).

cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico2_w CACHE STRING "Board: pico2_w or pico_w")

include(pico_sdk_import.cmake)

option(GCBBA_RELEASE "Leave out the serial console and the bus statistics" ON)

project(gcbba C CXX ASM)
set(CMAKE_C_STANDARD 11)

if (PICO_SDK_VERSION_MAJOR LESS 2)
    message(FATAL_ERROR "Pico SDK 2.0 or later is required")
endif ()

pico_sdk_init()

if (NOT TARGET pico_cyw43_arch_none)
    message(FATAL_ERROR "PICO_BOARD '${PICO_BOARD}' has no Wi-Fi chip: use pico2_w or pico_w")
endif ()

add_executable(gcbba
    src/main.c
    src/exi_phy.c
    src/net_bridge.c
    lib/bba/bba.c
)

target_include_directories(gcbba PRIVATE include lib/bba src)
target_compile_options(gcbba PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(gcbba PRIVATE
    GCBBA_BOARD="${PICO_BOARD}"
    # Sets the defaults in include/config.h; GCBBA_DEFINES still wins.
    GCBBA_RELEASE=$<BOOL:${GCBBA_RELEASE}>
    # main.c sets the Wi-Fi SPI divider to match the overclocked clk_sys.
    CYW43_PIO_CLOCK_DIV_DYNAMIC=1
    # Do not hold up start-up waiting for a USB terminal.
    PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
    ${GCBBA_DEFINES}
)

target_link_libraries(gcbba
    pico_stdlib
    pico_multicore
    pico_cyw43_arch_none   # Wi-Fi driver only: no lwIP, frames are bridged raw
    hardware_pio
    hardware_dma
    hardware_pwm
    hardware_flash
    hardware_vreg
)

pico_enable_stdio_usb(gcbba 1)
pico_enable_stdio_uart(gcbba 0)
pico_add_extra_outputs(gcbba)
