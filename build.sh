#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Usage: ./build.sh [board] [extra cmake arguments...]
#
#   PICO_SDK_PATH        Pico SDK 2.x
#   PICO_TOOLCHAIN_PATH  optional arm-none-eabi prefix
#   BUILD_DIR            build directory (default: build/<board>)
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
board=waveshare_rp2350_zero
if [[ $# -gt 0 && $1 != -* ]]; then
    board=$1
    shift
fi
build=${BUILD_DIR:-$here/build/$board}

if [[ -z ${PICO_SDK_PATH:-} ]]; then
    if [[ -d $here/pico-sdk ]]; then
        export PICO_SDK_PATH=$here/pico-sdk
    elif [[ -d $here/../toolchain/pico-sdk ]]; then
        export PICO_SDK_PATH=$here/../toolchain/pico-sdk
    else
        echo "Set PICO_SDK_PATH to a Pico SDK 2.x checkout." >&2
        exit 1
    fi
fi
if [[ -z ${PICO_TOOLCHAIN_PATH:-} && -d $here/../toolchain/arm-none-eabi ]]; then
    export PICO_TOOLCHAIN_PATH=$here/../toolchain/arm-none-eabi
fi

args=(-DPICO_BOARD="$board" -DCMAKE_BUILD_TYPE=Release)
if [[ -x $here/../toolchain/venv/bin/python3 ]]; then
    args+=(-DPython3_EXECUTABLE="$here/../toolchain/venv/bin/python3")
fi
if [[ -d $here/../toolchain/picotool ]]; then
    args+=(-Dpicotool_DIR="$here/../toolchain/picotool")
fi
command -v ninja >/dev/null && args+=(-G Ninja)

git -C "$here" submodule update --init --recursive

cmake -S "$here" -B "$build" "${args[@]}" "$@"
cmake --build "$build" --parallel "$(nproc)"
echo "Firmware: $build/canokey.uf2"
