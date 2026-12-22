# StarCraft 64 3DS build (devkitARM). Sources: ../rt (minus plat_win.c) + ../gen
.SUFFIXES:
ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM")
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

APP_TITLE       := StarCraft 64
APP_DESCRIPTION := Unofficial 3DS port (needs your own ROM)
APP_AUTHOR      := Tamamo-no-Bae
APP_ICON        := $(TOPDIR)/icon.png
TARGET          := sc64
BUILD           := build

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -marm
CFLAGS  := -O2 -w -mword-relocations -fno-strict-aliasing -fwrapv -ffunction-sections $(ARCH) -D__3DS__ $(EXTRA_CFLAGS)
CFLAGS  += $(INCLUDE)
LDFLAGS  = -specs=3dsx.specs $(ARCH) -Wl,-Map,$(notdir $*.map) -Wl,--gc-sections
LIBS    := -lctru -lm
LIBDIRS := $(CTRULIB)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(CURDIR)/../rt $(CURDIR)/../gen
export DEPSDIR  := $(CURDIR)/$(BUILD)
CFILES := $(filter-out plat_win.c,$(notdir $(wildcard ../rt/*.c))) $(notdir $(wildcard ../gen/*.c))
export LD       := $(CC)
export OFILES   := $(CFILES:.c=.o)
export INCLUDE  := -I$(CURDIR)/../rt -I$(CURDIR)/../gen $(foreach dir,$(LIBDIRS),-I$(dir)/include)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export _3DSXDEPS := $(OUTPUT).smdh
export _3DSXFLAGS += --smdh=$(OUTPUT).smdh
.PHONY: $(BUILD) clean all
all: $(BUILD)
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -fr $(BUILD) $(TARGET).3dsx $(TARGET).smdh $(TARGET).elf
else
$(OUTPUT).3dsx : $(OUTPUT).elf $(_3DSXDEPS)
$(OUTPUT).elf  : $(OFILES)
-include $(DEPSDIR)/*.d
endif
