# Paths
PROJECT_DIR := $(CURDIR)
BUILD_DIR := $(PROJECT_DIR)/build
RELEASE_DIR := $(BUILD_DIR)/release
DEBUG_DIR := $(BUILD_DIR)/debug
SCRIPT_DIR := $(PROJECT_DIR)/scripts

# Toolchain setup
export PATH := $(IDF_PATH)/tools:$(PATH)

# Default serial port (override with `make flash PORT=/dev/ttyUSB1`)
PORT ?= /dev/ttyACM0
BAUD ?= 115200

# ESP-IDF environment
export BATCH_BUILD=1

# Each variant has its own build folder and sdkconfig, generated from the defaults
IDF_RELEASE := idf.py -B $(RELEASE_DIR) -D SDKCONFIG=$(RELEASE_DIR)/sdkconfig \
	-D SDKCONFIG_DEFAULTS="sdkconfig.defaults"
IDF_DEBUG := idf.py -B $(DEBUG_DIR) -D SDKCONFIG=$(DEBUG_DIR)/sdkconfig \
	-D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.debug"

.PHONY: all version menuconfig build flash monitor flash-monitor \
	menuconfig-debug build-debug flash-debug monitor-debug flash-monitor-debug \
	clean clean-release clean-debug fullclean reconfigure

all: build

version:
	python $(SCRIPT_DIR)/build_version.py $(BUILD_DIR)/version.h .

# --- Release (build/release) ---
menuconfig:
	$(IDF_RELEASE) menuconfig

build: version
	$(IDF_RELEASE) build

flash: build
	$(IDF_RELEASE) -p $(PORT) -b $(BAUD) flash

monitor:
	$(IDF_RELEASE) -p $(PORT) monitor

flash-monitor: build
	$(IDF_RELEASE) -p $(PORT) -b $(BAUD) flash monitor

reconfigure:
	$(IDF_RELEASE) reconfigure

# --- Debug (build/debug, memory logs, see sdkconfig.debug) ---
menuconfig-debug:
	$(IDF_DEBUG) menuconfig

build-debug: version
	$(IDF_DEBUG) build

flash-debug: build-debug
	$(IDF_DEBUG) -p $(PORT) -b $(BAUD) flash

monitor-debug:
	$(IDF_DEBUG) -p $(PORT) monitor

flash-monitor-debug: build-debug
	$(IDF_DEBUG) -p $(PORT) -b $(BAUD) flash monitor

# --- Cleaning ---
clean:
	rm -rf $(BUILD_DIR)

clean-release:
	rm -rf $(RELEASE_DIR)

clean-debug:
	rm -rf $(DEBUG_DIR)

fullclean:
	$(IDF_RELEASE) fullclean
	$(IDF_DEBUG) fullclean
