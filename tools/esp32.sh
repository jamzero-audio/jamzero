#!/usr/bin/env bash
# Builds and flashes the pedal's firmware; called by the Makefile (make setup | esp32 | flash | log).
# Usage: tools/esp32.sh setup|build|flash|log   with PORT (serial port) and PACKAGE (package folder) from the environment, both optional
# Needs no environment loaded first: it finds ESP-IDF in $IDF_PATH, else in ~/esp/esp-idf.
set -euo pipefail

version=6.1
root=$(cd "$(dirname "$0")/.." && pwd)
project=$root/platforms/esp32p4
build=$project/build-pedal
idf=${IDF_PATH:-$HOME/esp/esp-idf}
package=${PACKAGE:-$root/tests/fixtures/packages/p4bench}

die() { echo "error: $*" >&2; exit 1; }

# The Python environment ESP-IDF's installer made for this version (empty: not installed)
python_env() {
    local env
    for env in "${IDF_PYTHON_ENV_PATH:-}" "${IDF_TOOLS_PATH:-$HOME/.espressif}/python_env/idf${version}_py"*_env; do
        if [ -x "$env/bin/python" ]; then echo "$env"; return; fi
    done
}

# cmake and ninja are not part of ESP-IDF's installation on macOS
check_tools() {
    local tool
    for tool in cmake ninja; do
        "$tool" --version >/dev/null 2>&1 || die "$tool is missing: brew install cmake ninja"
    done
}

setup() {
    check_tools
    if [ ! -f "$idf/export.sh" ]; then
        echo "Downloading ESP-IDF $version into $idf (a few GB)"
        mkdir -p "$(dirname "$idf")"
        git clone --branch "v$version" --depth 1 --recursive --shallow-submodules https://github.com/espressif/esp-idf.git "$idf"
    fi
    "$idf/install.sh" esp32p4
    echo "ESP-IDF is ready: plug the board in and run 'make flash'"
}

# Loads ESP-IDF in this script only; its installed Python goes first, or export.sh may pick another version and fail
load_idf() {
    local env
    env=$(python_env)
    [ -f "$idf/export.sh" ] && [ -n "$env" ] || die "ESP-IDF $version is not installed: run 'make setup' once"
    check_tools
    export PATH="$env/bin:$PATH"
    mkdir -p "$build"
    set +eu
    # shellcheck disable=SC1091
    . "$idf/export.sh" >"$build/export.log" 2>&1
    set -eu
    command -v idf.py >/dev/null || { cat "$build/export.log" >&2; die "ESP-IDF did not load: run 'make setup'"; }
    case "$(idf.py --version 2>/dev/null)" in
        *"v$version"*) ;;
        *) die "$idf is not ESP-IDF $version" ;;
    esac
}

# The board's port: PORT, else the only USB serial bridge of its kind (WCH, vendor 1a86)
find_port() {
    if [ -n "${PORT:-}" ]; then echo "$PORT"; return; fi
    local ports
    ports=$(python -c 'from serial.tools import list_ports
print("\n".join(sorted(p.device for p in list_ports.comports() if p.vid == 0x1A86)))')
    [ -n "$ports" ] || die "no board found on USB: plug it in (or give PORT=/dev/cu.xxx)"
    [ "$(echo "$ports" | wc -l)" -eq 1 ] || die "several boards found, choose one with PORT=
$ports"
    echo "$ports"
}

# The generated sdkconfig is named after the settings it comes from: when they change a new one is made (ESP-IDF would keep the old values)
run_idf() {
    local settings
    settings=$(cat "$project/sdkconfig.defaults" "$project/sdkconfig.pedal" "$project/main/Kconfig.projbuild" | cksum | cut -d' ' -f1)
    idf.py -C "$project" -B "$build" -D SDKCONFIG="$build/sdkconfig-$settings" \
        -D SDKCONFIG_DEFAULTS="$project/sdkconfig.defaults;$project/sdkconfig.pedal" -D JAMZERO_P4_PACKAGE="$package" "$@"
}

check_package() {
    [ -f "$package/config.json" ] || die "no package in $package (config.json missing)"
    package=$(cd "$package" && pwd)
    echo "Presets baked into the firmware: $package"
}

case "${1:-}" in
    setup) setup ;;
    build)
        load_idf
        check_package
        run_idf build
        ;;
    flash)
        load_idf
        port=$(find_port)  # before the build: a missing board is said at once
        check_package
        run_idf build
        run_idf -p "$port" flash
        echo "Flashed the board on $port ('make log' shows its log)"
        ;;
    log)
        load_idf
        port=$(find_port)
        [ -f "$build/jamzero_p4.elf" ] || die "no firmware built yet: run 'make flash' first"
        run_idf -p "$port" monitor
        ;;
    *) die "usage: tools/esp32.sh setup|build|flash|log" ;;
esac
