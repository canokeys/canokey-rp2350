# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.17)

set(CANOKEY_CORE_DIR ${CMAKE_CURRENT_LIST_DIR}/canokey-core)

if(NOT DEFINED PICO_BOARD)
    set(PICO_BOARD waveshare_rp2350_zero CACHE STRING "Pico SDK board")
endif()
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Cortex-M33, secure mode")
list(APPEND PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/boards)

include(${CMAKE_CURRENT_LIST_DIR}/pico_sdk_import.cmake)
project(canokey-rp2350 C CXX ASM)
pico_sdk_init()

set(CANOKEY_TOUCH_GPIO "" CACHE STRING "GPIO of an external touch button, in addition to BOOTSEL")
option(CANOKEY_TOUCH_ACTIVE_HIGH "The external touch button drives its GPIO high when touched" OFF)
set(CANOKEY_LFS_BLOCKS 128 CACHE STRING "4 KiB flash blocks used by the file system. Changing it loses all data")

set(USE_MBEDCRYPTO ON CACHE BOOL "" FORCE)
set(USE_OPENSSL_CURVE448 OFF CACHE BOOL "" FORCE)
set(TF_PSA_CRYPTO_CONFIG_FILE ${CMAKE_CURRENT_LIST_DIR}/include/canokey_psa_config.h CACHE FILEPATH "" FORCE)
set(TF_PSA_CRYPTO_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)

include(${CANOKEY_CORE_DIR}/versions.cmake)
find_program(CARGO cargo REQUIRED)

add_subdirectory(${CANOKEY_CORE_DIR}/third_party/canokey-crypto canokey-crypto)

add_library(littlefs STATIC
    ${CANOKEY_CORE_DIR}/third_party/littlefs/lfs.c
    ${CANOKEY_CORE_DIR}/third_party/littlefs/lfs_util.c
)
target_include_directories(littlefs PUBLIC ${CANOKEY_CORE_DIR}/third_party/littlefs)
target_compile_definitions(littlefs PRIVATE LFS_NO_DEBUG LFS_NO_WARN LFS_NO_ERROR LFS_NO_ASSERT)

add_library(canokey-crypto-facade STATIC
    ${CANOKEY_CORE_DIR}/crates/crypto-backend/c/key_crypto.c
    ${CANOKEY_CORE_DIR}/crates/crypto-backend/c/mac_crypto.c
    ${CANOKEY_CORE_DIR}/crates/crypto-backend/c/piv_crypto.c
)
target_include_directories(canokey-crypto-facade PUBLIC
    ${CANOKEY_CORE_DIR}/include
    ${CANOKEY_CORE_DIR}/crates/platform-api/include
    ${CANOKEY_CORE_DIR}/crates/crypto-backend/include
    ${CANOKEY_CORE_DIR}/third_party/canokey-crypto/include
)
target_compile_definitions(canokey-crypto-facade PUBLIC
    CANOKEY_APPLET_OPENPGP
    CANOKEY_APPLET_CTAP
    CANOKEY_APPLET_PIV
    USE_MBEDCRYPTO
)
target_link_libraries(canokey-crypto-facade PUBLIC canokey-crypto)

set(RUST_TARGET thumbv8m.main-none-eabi)
set(RUST_LIB ${CMAKE_CURRENT_BINARY_DIR}/cargo/${RUST_TARGET}/release/libcanokey_rp2350.a)
add_custom_target(canokey-rp2350-rust
    COMMAND ${CMAKE_COMMAND} -E env
        "CANOKEY_ADMIN_VERSION=${CANOKEY_ADMIN_VERSION}"
        "CANOKEY_CORE_SHA=rp2350"
        "CANOKEY_USB_PRODUCT=CanoKey"
        "CARGO_TARGET_DIR=${CMAKE_CURRENT_BINARY_DIR}/cargo"
        cargo +nightly-2026-09-04 build --manifest-path ${CMAKE_CURRENT_LIST_DIR}/Cargo.toml
            --release --target ${RUST_TARGET}
    BYPRODUCTS ${RUST_LIB}
    WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
    VERBATIM
)

add_executable(canokey
    main.c
    device.c
    usb_dcd.c
    flash.c
    storage.c
    flash_config.c
    rng.c
    crypto_port.c
    attestation.c
    provision.c
)
add_dependencies(canokey canokey-rp2350-rust)
pico_generate_pio_header(canokey ${CMAKE_CURRENT_LIST_DIR}/ws2812.pio)

target_include_directories(canokey PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${CANOKEY_CORE_DIR}/third_party/littlefs
    ${CANOKEY_CORE_DIR}/third_party/canokey-crypto/include
)
target_compile_definitions(canokey PRIVATE CANOKEY_LFS_BLOCKS=${CANOKEY_LFS_BLOCKS})
if(NOT CANOKEY_TOUCH_GPIO STREQUAL "")
    target_compile_definitions(canokey PRIVATE
        CANOKEY_TOUCH_GPIO=${CANOKEY_TOUCH_GPIO}
        CANOKEY_TOUCH_ACTIVE_HIGH=$<BOOL:${CANOKEY_TOUCH_ACTIVE_HIGH}>
    )
endif()

target_link_libraries(canokey
    ${RUST_LIB}
    canokey-crypto-facade
    canokey-crypto
    littlefs
    pico_stdlib
    pico_unique_id
    pico_sha256
    hardware_flash
    hardware_irq
    hardware_pio
    hardware_resets
    hardware_sync
    hardware_timer
)
target_link_options(canokey PRIVATE -Wl,--undefined=ck_rp2350_main)

if(NOT PICO_FLASH_SIZE_BYTES)
    message(FATAL_ERROR "The board header must set PICO_FLASH_SIZE_BYTES with pico_board_cmake_set_default")
endif()
set(PICO_FLASH_SIZE_BYTES_STRING "${PICO_FLASH_SIZE_BYTES} - (${CANOKEY_LFS_BLOCKS} + 3) * 4096")
configure_file(
    ${PICO_SDK_PATH}/src/rp2_common/pico_standard_link/pico_flash_region.template.ld
    ${CMAKE_CURRENT_BINARY_DIR}/ld/pico_flash_region.ld
)
pico_add_linker_script_override_path(canokey ${CMAKE_CURRENT_BINARY_DIR}/ld FILES pico_flash_region.ld)

pico_set_program_name(canokey "canokey")
pico_set_program_description(canokey "CanoKey firmware for RP2350")
pico_enable_stdio_uart(canokey 0)
pico_enable_stdio_usb(canokey 0)
pico_add_extra_outputs(canokey)
