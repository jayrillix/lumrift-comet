# Lumrift Comet: builds comet-$(CORE).nro from this player and one libretro core.
#   make CORE=fceumm CORE_LIB=/path/to/fceumm_libretro_libnx.a
# SPDX-License-Identifier: MIT
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

CORE      ?= core
CORE_LIB  ?= $(TOPDIR)/core.a
CORE_SOURCE ?= unknown
TITLE     ?= Lumrift Comet ($(CORE))
VERSION   ?= 0.1.0
TARGET    := comet-$(CORE)
BUILD     := build-$(CORE)
SOURCES   := source lc rc/src rc/src/rcheevos rc/src/rhash rc/src/rapi
INCLUDES  := include lc-include rc/include rc/src
APP_TITLE   := $(TITLE)
APP_AUTHOR  := Jayrillix
APP_VERSION := $(VERSION)
ICON        := icon.jpg

ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS   := -g -Wall -O2 -ffunction-sections $(ARCH) $(DEFINES) $(INCLUDE) -D__SWITCH__ \
            -DCOMET_CORE=\"$(CORE)\" -DCOMET_CORE_SOURCE=\"$(CORE_SOURCE)\" -DCOMET_VERSION=\"$(VERSION)\" \
            -DRC_CLIENT_SUPPORTS_HASH -DRC_DISABLE_LUA \
            `$(PREFIX)pkg-config --cflags sdl2 SDL2_ttf libcurl`
CXXFLAGS := $(CFLAGS) -std=gnu++17 -fno-rtti -fno-exceptions
ASFLAGS  := -g $(ARCH)
CFLAGS   += -D__STDC_CONSTANT_MACROS -DHAVE_LIBNX -DHAVE_ZLIB
# Some cores carry their own copy of a libretro-common file; the first definition wins.
LDFLAGS   = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) -Wl,--allow-multiple-definition
# GPU cores draw with OpenGL (Mesa): EGL/GLES are already what SDL2 uses on the Switch.
LIBS     := $(CORE_LIB) `$(PREFIX)pkg-config --libs sdl2 SDL2_ttf libcurl` -lEGL -lGLESv2 -lglapi -ldrm_nouveau -lz -lnx -lstdc++ -lm
LIBDIRS  := $(PORTLIBS) $(LIBNX)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)
CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
export LD := $(CXX)
export OFILES   := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o)
export INCLUDE  := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                   $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export APP_ICON := $(TOPDIR)/$(ICON)
export NROFLAGS += --icon=$(APP_ICON) --nacp=$(CURDIR)/$(TARGET).nacp
export CORE CORE_LIB
.PHONY: $(BUILD) clean all
all: $(BUILD)
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -fr build-* comet-*.nro comet-*.nacp comet-*.elf
else
DEPENDS := $(OFILES:.o=.d)
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf: $(OFILES)
-include $(DEPENDS)
endif
