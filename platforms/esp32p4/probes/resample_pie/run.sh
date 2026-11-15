#!/bin/sh
# Builds the PIE resampler kernel self-test and runs it in esp-emu: prints bit-exactness against the portable kernel and cycles per block.
# Needs ESP-IDF (run '. $IDF_PATH/export.sh' first) and esp-emu on PATH.
set -e
cd "$(dirname "$0")"
[ -n "$IDF_PATH" ] || { echo "run '. \$IDF_PATH/export.sh' first" >&2; exit 2; }
idf.py build >/dev/null
idf.py merge-bin >/dev/null
esp-emu --chip esp32p4 --firmware build/merged-binary.bin --exit-on PROBE_DONE 2>&1 | grep -E 'RESAMPLEPIE|Guru|PROBE'
