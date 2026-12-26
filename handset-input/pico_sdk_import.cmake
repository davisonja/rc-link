if(DEFINED ENV{PICO_SDK_PATH} AND (NOT PICO_SDK_PATH))
    set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
endif()

set(PICO_SDK_PATH "${PICO_SDK_PATH}" CACHE PATH "Path to the Raspberry Pi Pico SDK")
if(NOT PICO_SDK_PATH)
    message(FATAL_ERROR "Set PICO_SDK_PATH to a Pico SDK 2.1 or newer tree")
endif()

get_filename_component(PICO_SDK_PATH "${PICO_SDK_PATH}" REALPATH
                       BASE_DIR "${CMAKE_BINARY_DIR}")
include(${PICO_SDK_PATH}/pico_sdk_init.cmake)
