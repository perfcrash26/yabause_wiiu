# Yabause Wii U player, see player.c. The Wii U platform parts are in ../common.
#   make player CORE_A=<core .a> [BUILD_ID=<id>]   -> yabause.elf / yabause.rpx  (wut)
ROOT     := ../..
COMMON   := ../common
LRC      := $(ROOT)/yabause/src/libretro/libretro-common
BUILD_ID ?= dev
VERSION  ?= Yabause 0.9.15-Exp1
INCLUDES := -I$(LRC)/include -I. -I$(COMMON) -I$(ROOT)/yabause/src
DEFS     := -DPLAYER_BUILD=\"$(BUILD_ID)\" -DPLAYER_VERSION="\"$(VERSION)\""

# libretro-common parts a statically linked core leaves to the frontend
LRC_SRC := $(LRC)/streams/file_stream.c $(LRC)/streams/file_stream_transforms.c $(LRC)/compat/fopen_utf8.c \
           $(LRC)/compat/compat_posix_string.c $(LRC)/compat/compat_strl.c $(LRC)/compat/compat_strcasestr.c \
           $(LRC)/encodings/encoding_utf.c $(LRC)/file/file_path.c $(LRC)/string/stdstring.c $(LRC)/time/rtime.c \
           $(LRC)/vfs/vfs_implementation.c

WUT_ROOT ?= /opt/devkitpro/wut
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_CFLAGS := -O2 -g -Wall $(PPC_ARCH) -D__WIIU__ -D__WUT__ -D__wiiu__ -DWIIU -DMSB_FIRST \
              -ffunction-sections -fdata-sections -isystem $(WUT_ROOT)/include
SRC := player.c player_menu.c cart_db.c ui/ui.c $(COMMON)/present_gx2.c $(COMMON)/audio_ax.c $(COMMON)/fsraw_wiiu.c \
       $(COMMON)/log_wiiu.c $(COMMON)/pads_wiiu.c $(COMMON)/codegen_wiiu.c

.PHONY: player

player:
	rm -rf obj && mkdir -p obj
	for f in $(SRC) $(LRC_SRC); do \
	    $(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $$f -o obj/$$(basename $${f%.c}).o || exit 1; done
	$(PPC_CC) $(PPC_ARCH) -c $(COMMON)/blit_gsh.c -o obj/blit_gsh.o
	$(PPC_CC) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,yabause.map -Wl,--gc-sections \
	    -Wl,--wrap=__wut_fsa_read,--wrap=__wut_fsa_seek \
	    obj/*.o $(CORE_A) -lwut -lm -o yabause.elf
	elf2rpl yabause.elf yabause.rpx
