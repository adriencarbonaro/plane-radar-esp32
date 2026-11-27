# Paths
PROJECT_DIR := $(CURDIR)
BASE_BUILD_DIR := $(PROJECT_DIR)/build
RELEASE_DIR := $(BASE_BUILD_DIR)/release
DEBUG_DIR := $(BASE_BUILD_DIR)/debug
SCRIPT_DIR := $(PROJECT_DIR)/scripts

# Build mode: `make build` (release) or `make build MODE=debug`
MODE ?= release

ifeq ($(MODE),release)
  BUILD_DIR := $(RELEASE_DIR)
  SDKCONFIG_DEFAULTS := sdkconfig.defaults
else ifeq ($(MODE),debug)
  BUILD_DIR := $(DEBUG_DIR)
  SDKCONFIG_DEFAULTS := sdkconfig.defaults;sdkconfig.debug
else
  $(error MODE must be "release" or "debug", got "$(MODE)")
endif

# Toolchain setup
export PATH := $(IDF_PATH)/tools:$(PATH)

# Default serial port (override with `make flash PORT=/dev/ttyUSB1`)
PORT ?= /dev/ttyACM0
BAUD ?= 115200

# ESP-IDF environment
export BATCH_BUILD=1

# Each mode has its own build folder and sdkconfig, generated from the defaults
IDF := idf.py -B $(BUILD_DIR) -D SDKCONFIG=$(BUILD_DIR)/sdkconfig \
	-D SDKCONFIG_DEFAULTS="$(SDKCONFIG_DEFAULTS)"

.PHONY: all version menuconfig build flash monitor flash-monitor \
	clean clean-all fullclean reconfigure

all: build

version:
	python $(SCRIPT_DIR)/build_version.py $(BUILD_DIR)/version.h .

menuconfig:
	$(IDF) menuconfig

build: version
	$(IDF) build

flash: build
	$(IDF) -p $(PORT) -b $(BAUD) flash

monitor:
	$(IDF) -p $(PORT) monitor

flash-monitor: build
	$(IDF) -p $(PORT) -b $(BAUD) flash monitor

reconfigure:
	$(IDF) reconfigure

# Removes the current mode's build folder only
clean:
	rm -rf $(BUILD_DIR)

# Removes both modes
cleanall:
	rm -rf $(BASE_BUILD_DIR)

fullclean:
	$(IDF) fullclean
