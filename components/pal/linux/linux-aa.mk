# Shared Linux Android Auto / BlueZ feature configuration.
# Full builds must explicitly provide all runtime libraries. A minimal
# diagnostic image must opt out with LINUX_AA_ENABLED=0.
LINUX_AA_ENABLED ?= 1
SYSROOT := $(shell $(CC) -print-sysroot 2>/dev/null)
HAVE_MBEDTLS := $(shell [ -f "$(SYSROOT)/usr/include/mbedtls/ssl.h" ] && echo 1 || echo 0)
HAVE_FFMPEG  := $(shell [ -f "$(SYSROOT)/usr/include/libavcodec/avcodec.h" ] && echo 1 || echo 0)
HAVE_DBUS    := $(shell [ -f "$(SYSROOT)/usr/include/dbus-1.0/dbus/dbus.h" ] && echo 1 || echo 0)
ifeq ($(LINUX_AA_ENABLED),1)
ifneq ($(HAVE_MBEDTLS)$(HAVE_FFMPEG)$(HAVE_DBUS),111)
$(error Android Auto enabled but required mbedTLS, FFmpeg or D-Bus development files missing from $(SYSROOT); rebuild the shared Linux feature packages or explicitly select LINUX_AA_ENABLED=0)
endif
CFLAGS += -DPAL_LINUX_AA_ENABLED=1
endif
ifeq ($(HAVE_MBEDTLS),1)
CFLAGS += -DRPI_HAVE_MBEDTLS=1
LDFLAGS += -Wl,--export-dynamic-symbol=mbedtls_x509_get_time -lmbedtls -lmbedx509 -lmbedcrypto
endif
ifeq ($(HAVE_FFMPEG),1)
CFLAGS += -DRPI_HAVE_FFMPEG=1
LDFLAGS += -lavcodec -lavutil
endif
ifeq ($(HAVE_DBUS),1)
CFLAGS += -DRPI_HAVE_DBUS=1 -I$(SYSROOT)/usr/include/dbus-1.0 -I$(SYSROOT)/usr/lib/dbus-1.0/include
LDFLAGS += -ldbus-1
endif

# Shared, optional CarPlay projection receiver. Provider is off unless a
# local licensed sidecar socket is explicitly configured.
CFLAGS += -I$(REPO_ROOT)/components/pal/linux/carplay
VPATH += $(REPO_ROOT)/components/pal/linux/carplay
CSRCS += projection_owner.c cp_receiver.c rpi_carplay.c

# Optional Cedrus stateless H264 backend, enabled only for tested Linux images.
LINUX_CEDRUS_ENABLED ?= 0
ifeq ($(LINUX_CEDRUS_ENABLED),1)
CEDRUS_PKGS = gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0
CEDRUS_PC = PKG_CONFIG_SYSROOT_DIR="$(SYSROOT)" PKG_CONFIG_LIBDIR="$(SYSROOT)/usr/lib/pkgconfig:$(SYSROOT)/usr/share/pkgconfig" pkg-config
ifeq ($(shell $(CEDRUS_PC) --exists $(CEDRUS_PKGS) && echo 1),1)
CFLAGS += -DRPI_HAVE_GST_CEDRUS=1 -I$(REPO_ROOT)/components/pal/linux/video $(shell $(CEDRUS_PC) --cflags $(CEDRUS_PKGS))
LDFLAGS += $(shell $(CEDRUS_PC) --libs $(CEDRUS_PKGS))
VPATH += $(REPO_ROOT)/components/pal/linux/video
CSRCS += pal_cedrus.c
else
$(error LINUX_CEDRUS_ENABLED=1 requires cross-compiled GStreamer app/video libraries)
endif
endif
