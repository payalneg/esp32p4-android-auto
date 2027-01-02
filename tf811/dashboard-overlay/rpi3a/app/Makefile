# Super VESC Display — Raspberry Pi 3 Model A+ (AArch64 Linux fbdev + evdev)
#
# Cross-compile using Buildroot's Bootlin AArch64 glibc toolchain:
#   export PATH="$HOME/buildroot/output/host/bin:$PATH"
#   make -j$(nproc)

APP_DIR     := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO_ROOT   := $(abspath $(APP_DIR)/../..)
PRJ_DIR     := $(REPO_ROOT)/Super_VESC_Display
LVGL_DIR    := $(PRJ_DIR)
LVGL_DIR_NAME := lvgl
SIM_BACKEND := $(PRJ_DIR)/lvgl-simulator/sim_backend

CROSS_COMPILE ?= aarch64-linux-
CC      := $(CROSS_COMPILE)gcc
AR      := $(CROSS_COMPILE)ar
STRIP   := $(CROSS_COMPILE)strip

BUILD_DIR   ?= $(APP_DIR)/build
OBJ_DIR     := $(BUILD_DIR)/obj
GEN_OBJ_DIR := $(OBJ_DIR)/generated
BIN_DIR     := $(BUILD_DIR)/bin
TARGET      := $(BIN_DIR)/vesc-display

CFLAGS := -O2 -std=gnu11 -Wall -Wno-unused-function -Wno-unused-variable -Wno-deprecated-declarations
CFLAGS += -march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -ffunction-sections -fdata-sections -DTF811_PORT=1 -DPAL_BOARD_HAS_CAN=0 -DPAL_BOARD_HAS_VESC_USB=0
CFLAGS += -MMD -MP
CFLAGS += -DLV_CONF_INCLUDE_SIMPLE=1
CFLAGS += -DLV_SIMSHIM=1
CFLAGS += -DSVD_WIDE_UI=1
CFLAGS += -DENABLE_WALL_CLOCK=0
CFLAGS += -Dg_kb_top_layer=reference
RPI_VER := $(shell tr -d '\r\n' < $(REPO_ROOT)/version.txt 2>/dev/null || echo 1.4.12)-tf811
CFLAGS += -DRPI3A_PORT=1 -DRPI_APP_VERSION=\"$(RPI_VER)\"
CFLAGS += -DBSP_SD_MOUNT_POINT=\"/vescfs\"

# App dir + POSIX RTOS/lwIP shims first so our lv_conf.h and POSIX shims win.
CFLAGS += -I$(APP_DIR)
CFLAGS += -I$(APP_DIR)/shim
CFLAGS += -I$(PRJ_DIR)
CFLAGS += -I$(PRJ_DIR)/$(LVGL_DIR_NAME)
CFLAGS += -I$(PRJ_DIR)/$(LVGL_DIR_NAME)/src
CFLAGS += -I$(SIM_BACKEND)/shim
CFLAGS += -I$(SIM_BACKEND)
CFLAGS += -I$(REPO_ROOT)/main
CFLAGS += -I$(REPO_ROOT)/components/vesc_can/include
CFLAGS += -I$(REPO_ROOT)/components/vesc_config/include
CFLAGS += -I$(REPO_ROOT)/components/vesc_config
CFLAGS += -I$(REPO_ROOT)/components/vesc_ui/include
CFLAGS += -I$(REPO_ROOT)/components/dev_settings/include
CFLAGS += -I$(REPO_ROOT)/components/pal/include
CFLAGS += -I$(REPO_ROOT)/components/trip_log/include
CFLAGS += $(EXTRA_CFLAGS)

CFLAGS += -I$(HOME)/tf811-work/arm-libs/install/include
LDFLAGS := -Wl,--gc-sections -Wl,--wrap=lv_async_call -L$(HOME)/tf811-work/arm-libs/install/lib -lm -lpthread -lpng -lz -latomic

# One feature configuration for all Linux board profiles.
include $(REPO_ROOT)/components/pal/linux/linux-aa.mk

# LVGL 8.3.10 core
include $(LVGL_DIR)/$(LVGL_DIR_NAME)/lvgl.mk

# Generated GUI Guider screens, fonts, images
include $(PRJ_DIR)/generated/generated.mk

# Custom Super VESC Display screens & themes
include $(PRJ_DIR)/custom/custom.mk

# Firmware-shared backend & device screens (compiled via sim_backend shims)
VC_DIR       := $(REPO_ROOT)/components/vesc_config
VESC_CAN_DIR := $(REPO_ROOT)/components/vesc_can

CSRCS += rpi_backend.c rpi_trip_log.c pal_linux.c
CSRCS += vesc_config_runtime.c vesc_config_serdes.c
CSRCS += $(notdir $(wildcard $(VC_DIR)/generated/*.c))
CSRCS += buffer.c crc.c
CSRCS += files_screen.c
CSRCS += notif_toast.c idle_screen.c music_info_view.c aabridge_font_24.c aabridge_font_32.c aabridge_font_48.c
CSRCS += nav_map.c nav_route.c nav_screen.c nav_style.c nav_tiles.c nav_tile_store.c nav_vector.c
CSRCS += aa_frame.c aa_proto.c

ifeq ($(HAVE_MBEDTLS),1)
CSRCS += aa_tls.c aa_handshake.c aa_service.c aa_x509_patch.c rpi_x509_interpose.c
endif

# RPi 3A+ HAL, persistent settings, VESC USB/SocketCAN link, video, OTA/HTTP & AAP/BT/BLE servers
CSRCS += main.c rpi_fbdev.c rpi_evdev.c aa_stub.c rpi_settings.c rpi_vesc.c rpi_video.c rpi_aa_overlay.c rpi_img_jpeg.c rpi_ble_nav.c rpi_aa_server.c rpi_aa_bt.c rpi_ble_gatt.c rpi_ble_central.c rpi_ota.c rpi_http.c rpi_h264_pipe.c rpi_wifi_sta.c
ifeq ($(LINUX_AA_ENABLED),0)
CSRCS += tf811_touch_stub.c
else
CSRCS += rpi_touch_bridge.c
endif

# Auto-generated dashboard theme registrar
THEMES_AUTO := $(BUILD_DIR)/dashboard_themes_auto.c
GENTHEME_TOOL := $(REPO_ROOT)/scripts/gen_dashboard_themes.py
CSRCS += dashboard_themes_auto.c

VPATH := $(VPATH):$(APP_DIR):$(BUILD_DIR):$(SIM_BACKEND):$(VC_DIR):$(VC_DIR)/generated:$(VESC_CAN_DIR):$(REPO_ROOT)/components/pal/linux:$(REPO_ROOT)/main:$(REPO_ROOT)/main/fonts

COBJS    := $(addprefix $(OBJ_DIR)/,$(patsubst %.c,%.o,$(notdir $(CSRCS))))
GEN_OBJS := $(addprefix $(GEN_OBJ_DIR)/,$(patsubst %.c,%.o,$(GEN_CSRCS)))
DEPS     := $(COBJS:.o=.d) $(GEN_OBJS:.o=.d)

.PHONY: all clean

all: $(TARGET)

$(THEMES_AUTO): $(PRJ_DIR)/generated/gui_guider.h $(GENTHEME_TOOL)
	@mkdir -p $(dir $@)
	@python3 $(GENTHEME_TOOL) --header $< --out $@

$(OBJ_DIR)/dashboard_themes_auto.o: $(THEMES_AUTO)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(GEN_OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(COBJS) $(GEN_OBJS)
	@mkdir -p $(dir $@)
	$(AR) -csr $(GEN_OBJ_DIR)/libgenerated.a $(GEN_OBJS)
	$(CC) -o $@ $(COBJS) $(GEN_OBJ_DIR)/libgenerated.a $(LDFLAGS)
	$(STRIP) --strip-unneeded $@
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)

ifeq ($(HAVE_DBUS),0)
$(OBJ_DIR)/rpi_ble_central.o: CFLAGS += -DRPI_UNIT_TEST
endif
