#---------------------------------------------------------------------------------
# TriCord Notifier: a Luma3DS background sysmodule (0004013000DC0D02.cxi) that keeps checking Discord
# while TriCord is closed. Based on 3DS Achievements' tracker (GPLv3): its overlay, heap and Luma calls.
#   make        -> notifier.cxi (TriCord's build puts it in romfs/notifier/, the app installs it)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET		:=	notifier
NO_SMDH		:=	1
BUILD		:=	build
# mbedtls/ holds mbedTLS 2.28 (library/ and include/), copied there by TriCord's build.sh; built with
# mbedtls_config.h (a TLS client only) instead of portlibs' full build: ~250 KB less resident memory.
SOURCES		:=	source mbedtls/library
INCLUDES	:=	source mbedtls/include .

ARCH	:=	-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

CFLAGS	:=	-g -Wall -Wextra -Os -mword-relocations -ffunction-sections -fdata-sections $(ARCH)
CFLAGS	+=	$(INCLUDE) -D__3DS__ -DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"'
ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map)

LIBS	:= -lctru -lm
LIBDIRS	:= $(CTRULIB)

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
export LD	:=	$(CC)
export OFILES	:=	$(CFILES:.c=.o) $(SFILES:.s=.o)
export MBED_OBJS	:=	$(notdir $(patsubst %.c,%.o,$(wildcard mbedtls/library/*.c)))
export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

.PHONY: all clean

all: $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
	@echo building $(TARGET).cxi
	@makerom -f ncch -rsf $(TOPDIR)/notifier.rsf -elf $(OUTPUT).elf -o $(OUTPUT).cxi

$(BUILD):
	@mkdir -p $@

clean:
	@rm -fr $(BUILD) $(TARGET).elf $(TARGET).cxi

else

$(OUTPUT).elf	:	$(OFILES)

# Third-party code: its warnings are not ours.
$(MBED_OBJS): CFLAGS += -w

-include $(DEPSDIR)/*.d

endif
