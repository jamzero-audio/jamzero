#!/bin/sh
# Builds the ESP32-P4 harness and runs it in Espressif's emulator (esp-emu). Needs ESP-IDF (IDF_PATH) and esp-emu on PATH.
# Usage: run_emu.sh [--trace FILE]   (a trace gives per-task CPU time and a hot-function table)
set -e
cd "$(dirname "$0")"
[ -n "$IDF_PATH" ] || { echo "run '. \$IDF_PATH/export.sh' first" >&2; exit 2; }
command -v esp-emu >/dev/null || { echo "esp-emu not found (https://github.com/espressif/esp-emulator)" >&2; exit 2; }

idf.py build >/dev/null
idf.py merge-bin >/dev/null

extra=""
[ "$1" = "--trace" ] && extra="--elf build/audio_node_p4.elf --trace $2 --trace-pc-period 4"
# shellcheck disable=SC2086
esp-emu --chip esp32p4 --firmware build/merged-binary.bin --timeout 900 --exit-on AUDIONODE_P4_RESULT $extra 2>&1 |
    grep -vE '^(I|W) \(|^\[INFO|^ +[╻┏━┫┗╹]|^MEPC|^Core|^[A-Z0-9/]+ +: 0x'
