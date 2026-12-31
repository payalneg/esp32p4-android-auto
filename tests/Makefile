# Host C Parity Test Suite (ESP32-P4 reference vs Raspberry Pi)
# Runs natively on Linux / WSL with AddressSanitizer + UBSan in ~1 second.

CC       := gcc
TESTS_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT := $(abspath $(TESTS_DIR)/..)
BUILD_DIR ?= $(TESTS_DIR)/build

CFLAGS := -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -DRPI_UNIT_TEST=1 -DRPI3A_PORT=1
CFLAGS += -I$(TESTS_DIR)
CFLAGS += -I$(TESTS_DIR)/shims
CFLAGS += -I$(TESTS_DIR)/mocks
CFLAGS += -I$(REPO_ROOT)/rpi3a/app
CFLAGS += -I$(REPO_ROOT)/Super_VESC_Display/custom
CFLAGS += -I$(REPO_ROOT)/components/dev_settings/include
CFLAGS += -I$(REPO_ROOT)/components/vesc_can/include
CFLAGS += -I$(REPO_ROOT)/main

LDFLAGS := -lm -lpthread -fsanitize=address,undefined

COMMON_SRCS := \
	$(TESTS_DIR)/shims/test_esp_shim.c \
	$(TESTS_DIR)/mocks/ui_sink.c \
	$(REPO_ROOT)/components/vesc_can/buffer.c \
	$(REPO_ROOT)/components/vesc_can/crc.c \
	$(REPO_ROOT)/Super_VESC_Display/custom/settings_wrapper.c

SUITES := \
	$(BUILD_DIR)/test_battery_parity \
	$(BUILD_DIR)/test_vesc_protocol_parity \
	$(BUILD_DIR)/test_settings_parity \
	$(BUILD_DIR)/test_ble_bms_pas_parity

.PHONY: all test clean

all: $(SUITES)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/test_battery_parity: $(TESTS_DIR)/test_battery_parity.c $(COMMON_SRCS) \
		$(REPO_ROOT)/components/dev_settings/vesc_battery_calc.c \
		$(REPO_ROOT)/components/dev_settings/dev_settings.c \
		$(REPO_ROOT)/rpi3a/app/rpi_vesc.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/test_vesc_protocol_parity: $(TESTS_DIR)/test_vesc_protocol_parity.c $(COMMON_SRCS) \
		$(REPO_ROOT)/components/vesc_can/packet_parser.c \
		$(REPO_ROOT)/components/vesc_can/vesc_rt_data.c \
		$(REPO_ROOT)/rpi3a/app/rpi_vesc.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/test_settings_parity: $(TESTS_DIR)/test_settings_parity.c $(COMMON_SRCS) \
		$(REPO_ROOT)/components/dev_settings/dev_settings.c \
		$(REPO_ROOT)/rpi3a/app/rpi_settings.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/test_ble_bms_pas_parity: $(TESTS_DIR)/test_ble_bms_pas_parity.c \
		$(TESTS_DIR)/shims/test_esp_shim.c \
		$(REPO_ROOT)/components/vesc_can/crc.c \
		$(REPO_ROOT)/components/vesc_can/packet_parser.c \
		$(REPO_ROOT)/Super_VESC_Display/custom/settings_wrapper.c \
		$(REPO_ROOT)/rpi3a/app/rpi_ble_central.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS)

test: $(SUITES)
	@failed=0; \
	for s in $(SUITES); do \
		echo ""; \
		if ! "$$s"; then failed=1; fi; \
	done; \
	echo ""; \
	if [ $$failed -ne 0 ]; then \
		echo "SOME TEST SUITES FAILED"; \
		exit 1; \
	else \
		echo "ALL TEST SUITES PASSED"; \
	fi

clean:
	rm -rf $(BUILD_DIR)
