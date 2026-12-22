#!/bin/sh
# Stages probe: cycles per block of every effect type at its default settings, at rest and with notes, to compare the emulator and the board.
#   ./run.sh          builds and runs it in esp-emu (about one cycle per instruction, no PSRAM latency: not silicon time)
#   ./run.sh flash    builds, flashes the board on the USB cable ($ESPPORT, else the first /dev/cu.usbmodem*) and prints its output
# Needs ESP-IDF (run '. $IDF_PATH/export.sh' first), and esp-emu on PATH for the emulator.
set -e
cd "$(dirname "$0")"
[ -n "$IDF_PATH" ] || { echo "run '. \$IDF_PATH/export.sh' first" >&2; exit 2; }
idf.py build >/dev/null
if [ "$1" = "flash" ]; then
    PORT=${ESPPORT:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -1)}
    [ -n "$PORT" ] || { echo "no board on a USB port" >&2; exit 2; }
    idf.py -p "$PORT" flash >/dev/null
    python3 -c "
import serial, sys, time
s = serial.Serial('$PORT', 115200, timeout=1)
end = time.time() + 600
while time.time() < end:
    line = s.readline().decode(errors='replace').rstrip()
    if line: print(line, flush=True)
    if 'PROBE_DONE' in line: break
"
else
    idf.py merge-bin >/dev/null
    esp-emu --chip esp32p4 --firmware build/merged-binary.bin --timeout 300 --exit-on PROBE_DONE 2>&1 | grep -E 'STAGE|Guru|PROBE|abort|assert'
fi
