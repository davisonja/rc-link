# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico_w CACHE STRING "Pico board")
set(BLUEPAD32_ROOT "" CACHE PATH "Pinned Bluepad32 source tree")
set(PICOWOTA_ROOT "" CACHE PATH "Pinned picowota source tree")
set(PICOWOTA_WIFI_SSID "" CACHE STRING "Wi-Fi used only by the OTA bootloader")
set(PICOWOTA_WIFI_PASS "" CACHE STRING "Wi-Fi password used only by the OTA bootloader")
set(RCLINK_PICOTOOL "" CACHE FILEPATH "picotool used to create the UF2")
if(NOT BLUEPAD32_ROOT)
    message(FATAL_ERROR "Set BLUEPAD32_ROOT to the Bluepad32 4.2.0 source tree")
endif()
if(NOT RCLINK_PICOTOOL)
    message(FATAL_ERROR "Set RCLINK_PICOTOOL to a picotool executable")
endif()
if(NOT PICOWOTA_ROOT)
    message(FATAL_ERROR "Set PICOWOTA_ROOT to the pinned picowota source tree")
endif()
if(NOT PICOWOTA_WIFI_SSID OR NOT PICOWOTA_WIFI_PASS)
    message(FATAL_ERROR "Set PICOWOTA_WIFI_SSID and PICOWOTA_WIFI_PASS")
endif()

# The Arduino RP2040 package currently bundles picotool 2.0 while Pico SDK
# 2.2 insists on downloading 2.1.1. RP2040 needs none of the newer signing or
# RP2350 processing, so generate its UF2 explicitly with the installed tool.
set(PICO_NO_PICOTOOL 1 CACHE BOOL "Use the installed RP2040 UF2 converter" FORCE)

set(BTSTACK_ROOT ${PICO_SDK_PATH}/lib/btstack)
include(pico_sdk_import.cmake)

project(rclink_handset_input C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# picowota is a separate Wi-Fi bootloader. The application remains a
# Bluetooth-only CYW43/BTstack program and only asks the bootloader to run.
set(PICOWOTA_WIFI_AP 0 CACHE BOOL "Join the existing LAN" FORCE)
add_subdirectory(${PICOWOTA_ROOT} libpicowota)

# Bluepad32 and BTstack include these application-owned configuration headers
# while their own library sources are compiled.
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/include
    ${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/include
    ${BTSTACK_ROOT}/src
)

add_executable(${PROJECT_NAME}
    src/main.c
    src/bt_pad.c
    src/pad_logic.c
    src/wired_pad.c
)

target_include_directories(${PROJECT_NAME} PRIVATE
    src
    ../common
    ${BLUEPAD32_ROOT}/src/components/bluepad32/include
    ${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/include
    ${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/include
    ${BTSTACK_ROOT}/src
)

target_link_libraries(${PROJECT_NAME} PUBLIC
    pico_stdlib
    hardware_spi
    hardware_watchdog
    tinyusb_host
    pico_cyw43_arch_none
    pico_btstack_classic
    pico_btstack_cyw43
    picowota_reboot
    bluepad32
)

add_subdirectory(${BLUEPAD32_ROOT}/src/components/bluepad32 libbluepad32)

# The USB port hosts the wired pad, so it cannot also be a serial port. The
# handset-radio prints the wired-pad diagnostics (WIRED_PAD lines) instead.
pico_enable_stdio_usb(${PROJECT_NAME} 0)
pico_enable_stdio_uart(${PROJECT_NAME} 0)
picowota_build_combined(${PROJECT_NAME})

# picowota only knows the retired elf2uf2 helper. Convert its combined initial
# installation image with the pinned picotool used for the normal application.
add_custom_command(TARGET picowota_${PROJECT_NAME} POST_BUILD
    COMMAND "${RCLINK_PICOTOOL}" uf2 convert --quiet
            "${CMAKE_CURRENT_BINARY_DIR}/picowota_${PROJECT_NAME}.elf"
            "${CMAKE_CURRENT_BINARY_DIR}/picowota_${PROJECT_NAME}.uf2"
            --family rp2040
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/picowota_${PROJECT_NAME}.uf2"
    VERBATIM
)
