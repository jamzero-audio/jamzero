# The short commands of JamZero: `make` lists them. They only call CMake (presets) and ESP-IDF (tools/esp32.sh).
# Your own settings can go in local.mk (git-ignored), e.g. PACKAGE = /path/to/my/package

-include local.mk

# Where `make install` puts the app and the plugins
APP_DIR    ?= /Applications
PLUGIN_DIR ?= $(HOME)/Library/Audio/Plug-Ins
# The board's serial port (empty: found by itself) and the package baked into its flash (empty: packages/pedal, 17 amps)
PORT       ?=
PACKAGE    ?=

APP     := build/host/apps/desktop/JamZero.app
PLUGINS := build/host/plugins
# The ctest of the cmake in use (another one may come first in PATH)
CTEST    = "$$(dirname "$$(command -v cmake)")/ctest"
WEB      = platforms/web/package
# Emscripten runs Node.js for its own steps; the path in its config may be stale
export EM_NODE_JS ?= $(shell node -p process.execPath 2>/dev/null)
ESP32    = PORT="$(PORT)" PACKAGE="$(PACKAGE)" tools/esp32.sh

.DEFAULT_GOAL := help
.NOTPARALLEL:
.PHONY: help mac run install test setup esp32 flash log web web-demo

help:
	@echo "Mac"
	@echo "  make mac       build the app and the plugins"
	@echo "  make run       build and open the app"
	@echo "  make install   build and install the app and the plugins (CLAP, VST3, AU)"
	@echo "  make test      build everything and run the tests"
	@echo "ESP32-P4 pedal"
	@echo "  make setup     install ESP-IDF (once)"
	@echo "  make flash     build the firmware and flash the board on USB"
	@echo "  make esp32     build the firmware only"
	@echo "  make log       show the board's log (restarts it; Ctrl-] to quit)"
	@echo "Web (Emscripten: brew install emscripten; Node.js 20 or newer)"
	@echo "  make web       build jamzero.wasm and the TypeScript package (platforms/web/package) and test them"
	@echo "  make web-demo  serve a test page on http://localhost:8080 (the pedal's presets, your audio input)"
	@echo "Options: PORT=/dev/cu.xxx (several boards), PACKAGE=folder (presets baked into the firmware)"

mac:
	@cmake --preset host >/dev/null
	@cmake --build --preset host --target jamzero jamzero_plugin_all
	@echo "Built $(APP) and $(PLUGINS)/"

run: mac
	open "$(APP)"

install: mac
	@ditto "$(APP)" "$(APP_DIR)/JamZero.app"
	@ditto "$(PLUGINS)/JamZero.clap" "$(PLUGIN_DIR)/CLAP/JamZero.clap"
	@ditto "$(PLUGINS)/JamZero.vst3" "$(PLUGIN_DIR)/VST3/JamZero.vst3"
	@ditto "$(PLUGINS)/JamZero.component" "$(PLUGIN_DIR)/Components/JamZero.component"
	@echo "Installed JamZero.app in $(APP_DIR), the plugins in $(PLUGIN_DIR) (restart your DAW)"

test:
	@cmake --preset host >/dev/null
	@cmake --build --preset host
	@$(CTEST) --preset host

web:
	@emcmake cmake --preset wasm >/dev/null
	@cmake --build --preset wasm
	@cd $(WEB) && npm install --no-audit --no-fund >/dev/null && npm test

web-demo: web
	@node $(WEB)/bin/jamzero-pack.mjs $(or $(PACKAGE),packages/pedal) $(WEB)/demo/package.jzpk
	@echo "Open http://localhost:8080/demo/ (Ctrl-C to stop)"
	@cd $(WEB) && python3 -m http.server 8080 --bind 127.0.0.1

setup:
	@$(ESP32) setup

esp32:
	@$(ESP32) build

flash:
	@$(ESP32) flash

log:
	@$(ESP32) log
