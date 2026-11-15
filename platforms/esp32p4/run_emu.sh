#!/bin/sh
# Builds the ESP32-P4 harness and runs it in Espressif's emulator (esp-emu). Needs ESP-IDF (IDF_PATH) and esp-emu on PATH.
# Usage: run_emu.sh [--trace FILE]   (a trace gives per-task CPU time and a hot-function table)
# The ES8388 is a register-file I2C device (the emulator has no I2S, so audio stays synthetic).
# The network phase talks real UDP through the emulated EMAC to udp-peer processes on this machine
# (build them with the host build: cmake --build --preset host --target udp-peer).
set -e
cd "$(dirname "$0")"
[ -n "$IDF_PATH" ] || { echo "run '. \$IDF_PATH/export.sh' first" >&2; exit 2; }
command -v esp-emu >/dev/null || { echo "esp-emu not found (https://github.com/espressif/esp-emulator)" >&2; exit 2; }

UDP_PEER=${UDP_PEER:-../../build/host/apps/udp_peer/udp-peer}
[ -x "$UDP_PEER" ] || { echo "udp-peer not found at $UDP_PEER" >&2; exit 2; }
HOST_FWD_PORT=19000
# The emulator runs slower than the chip it models, so the peers start slowed down by this factor and then follow the device's measured speed
PEER_TIME_SCALE=${PEER_TIME_SCALE:-6}

idf.py build >/dev/null
idf.py merge-bin >/dev/null

extra=""
[ "$1" = "--trace" ] && extra="--elf build/audio_node_p4.elf --trace $2 --trace-pc-period 4"

# The peers start first and stay silent until the device sends its first datagram, so none is lost to a late start. They send
# to the device through the emulator's host forwarding; the device reaches them through its gateway address.
PIDFILE=/tmp/udp_peer.pid
rm -f "$PIDFILE"
"$UDP_PEER" --peers 3 --base-port 9101 --guest 127.0.0.1:$HOST_FWD_PORT --wait-for-device \
    --time-scale "$PEER_TIME_SCALE" --follow-device >/tmp/udp_peer.log 2>&1 &
echo $! >"$PIDFILE"
stop_peers() {
    [ -f "$PIDFILE" ] || return 0
    kill -TERM "$(cat "$PIDFILE")" 2>/dev/null || true
}
trap stop_peers EXIT

# shellcheck disable=SC2086
esp-emu --chip esp32p4 --firmware build/merged-binary.bin --timeout 900 --exit-on AUDIONODE_P4_RESULT \
    --i2c-dev 0:0x10 --net "user,hostfwd=udp:127.0.0.1:$HOST_FWD_PORT-:9000" $extra 2>&1 |
    grep --line-buffered -vE '^(I|W) \(|^\[INFO|^ +[╻┏━┫┗╹]|^MEPC|^Core|^[A-Z0-9/]+ +: 0x' |
    while IFS= read -r line; do
        printf '[%4ds] %s\n' "$SECONDS" "$line"
    done

stop_peers
sleep 1
echo "== Remote peers (host processes)"
grep -E '^UDP_PEER|device speed' /tmp/udp_peer.log | tail -8 || echo "(no summary: peers never started)"
