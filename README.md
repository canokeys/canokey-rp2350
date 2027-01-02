# CanoKey on RP2350

This repository runs the Rust CanoKey core on RP2350 development boards.
It provides FIDO2/WebAuthn over CTAPHID, OpenPGP, PIV and OATH over CCID,
WebUSB, and keyboard password output. There is no NFC.

The default build is unsigned. Flash storage is plaintext. The firmware does
not write OTP.

## Boards

| Board | Flash | LED |
| --- | --- | --- |
| `waveshare_rp2350_zero` (default) | 4 MiB | WS2812 GPIO16 |
| `rp2350mini` | 4 MiB | WS2812 GPIO22 |
| `rp2350mini_boya2m` | 2 MiB | WS2812 GPIO22 |

Other Pico SDK RP2350 board names also work if the board header sets
`PICO_FLASH_SIZE_BYTES`.

## Build

Needs Pico SDK 2.x, an `arm-none-eabi` toolchain, CMake, Python 3 with
`jinja2` and `jsonschema`, and Rust `nightly-2026-09-04` with target
`thumbv8m.main-none-eabi`.

```sh
git submodule update --init --recursive
PICO_SDK_PATH=/path/to/pico-sdk ./build.sh
./build.sh waveshare_rp2350_zero
```

The firmware is `build/<board>/canokey.uf2`.

| CMake option | Default | Meaning |
| --- | --- | --- |
| `CANOKEY_TOUCH_GPIO` | unset | Extra touch GPIO besides BOOTSEL |
| `CANOKEY_TOUCH_ACTIVE_HIGH` | `OFF` | Touch pin is active high |
| `CANOKEY_LFS_BLOCKS` | `128` | File system size in 4 KiB blocks |

## Install

Hold BOOT while plugging in the board, then copy `canokey.uf2` to the
`RP2350` drive. The first start formats storage and then waits for a power
cycle. After the next start, the device writes a serial number and a
self-signed P-384 attestation key.

Change the default admin, OpenPGP and PIV PINs before use.

## Use

- Touch: press BOOTSEL, or the optional extra button, when the LED blinks.
- LED: on by default; it blinks while waiting for a touch.
- Fast blinking after power-up, with no USB device, means start-up failed.

## Storage

The top of flash holds LittleFS, two config sectors and one unused sector.
Copying a new UF2 keeps stored data. Changing `CANOKEY_LFS_BLOCKS` or erasing
the whole flash clears it.

This basic firmware stores keys and PIN data unencrypted in external flash.

Licensed under [Apache-2.0](LICENSE). The `canokey-core` submodule keeps its
own license.
