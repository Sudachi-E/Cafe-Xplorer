#-------------------------------------------------------------------------------
.SUFFIXES:
#-------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)

PROJECT_DIR := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
ifeq ($(strip $(PROJECT_DIR)),)
PROJECT_DIR := $(TOPDIR)
endif

#-------------------------------------------------------------------------------
# APP_NAME sets the long name of the application
# APP_SHORTNAME sets the short name of the application
# APP_AUTHOR sets the author of the application
#-------------------------------------------------------------------------------
APP_NAME		:= Cafe-Xplorer
APP_SHORTNAME	:= Cafe-Xplorer
APP_AUTHOR		:= SudoTronics

WUHB_ICON		:=	meta/iconTex.tga
WUHB_TV_SPLASH	:=	meta/bootTvTex.tga
WUHB_DRC_SPLASH	:=	meta/bootDrcTex.tga
WUHB_BOOT_SOUND	:=	meta/bootSound.btsnd

wuhb_meta = $(firstword $(wildcard ../$(1)) $(wildcard $(PROJECT_DIR)/$(1)))

export APP_ICON		:=	$(call wuhb_meta,$(WUHB_ICON))
export APP_TV_SPLASH	:=	$(call wuhb_meta,$(WUHB_TV_SPLASH))
export APP_DRC_SPLASH	:=	$(call wuhb_meta,$(WUHB_DRC_SPLASH))

include $(DEVKITPRO)/wut/share/wut_rules

#-------------------------------------------------------------------------------
# TARGET is the name of the output
# BUILD is the directory where object files & intermediate files will be placed
# SOURCES is a list of directories containing source code
# DATA is a list of directories containing data files
# INCLUDES is a list of directories containing header files
#-------------------------------------------------------------------------------
TARGET		:=	Cafe-Xplorer
BUILD		:=	build
SOURCES		:=	source source/screens source/input source/utils source/utils/fatfs source/utils/unrar source/filemanager source/video source/audio \
			source/utils/archive source/utils/config source/utils/fs source/utils/network source/utils/ui source/utils/store \
			source/utils/wup
DATA		:=	data meta
INCLUDES	:=	source include source/screens

#-------------------------------------------------------------------------------
# options for code generation
#-------------------------------------------------------------------------------
CFLAGS	:=	-Wall -O2 -ffunction-sections \
			$(MACHDEP)

CFLAGS	+=	$(INCLUDE) -D__WIIU__ -D__WUT__ -DHAVE_CONFIG_H

CFLAGS	+=	-DRARDLL -DSILENT -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE

CXXFLAGS	:= $(CFLAGS) -std=gnu++20

ASFLAGS	:=	$(ARCH)
LDFLAGS	=	$(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map) -Wl,--wrap=fcntl

DEPS_DIR	:=	$(TOPDIR)/deps/install
FFMPEG_ARCHIVE	:=	$(DEPS_DIR)/lib/libavformat.a
SDL2_ARCHIVE	:=	$(DEPS_DIR)/lib/libSDL2.a

DEVKIT_BASH	:=	$(firstword $(wildcard $(DEVKITPRO)/msys2/usr/bin/bash.exe) $(wildcard $(DEVKITPRO)/msys2/usr/bin/bash) /usr/bin/bash)
DEVKITPPC_TOOLS	:=	$(if $(strip $(DEVKITPPC)),$(DEVKITPPC),$(DEVKITPRO)/devkitPPC)

LIBS	:=	-lrpxloader -lmocha -lSDL2_mixer -lmpg123 -lmodplug -logg $(FFMPEG_ARCHIVE) $(DEPS_DIR)/lib/libavcodec.a $(DEPS_DIR)/lib/libswscale.a $(DEPS_DIR)/lib/libavutil.a $(DEPS_DIR)/lib/libswresample.a -lm -lSDL2_image -lwebp $(SDL2_ARCHIVE) -lSDL2_ttf -lmupdf -lmupdf-third -lfreetype -lharfbuzz -lfreetype -lpng -lbz2 -lbrotlidec -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lbrotlicommon -lz -lzstd -lwut

#-------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level
# containing include and lib
#-------------------------------------------------------------------------------
WUMS_ROOT := $(DEVKITPRO)/wums
LIBDIRS	:=	$(DEPS_DIR) $(PORTLIBS) $(WUT_ROOT) $(WUT_ROOT)/usr $(WUMS_ROOT)

NATIVE_ARCHIVES := $(FFMPEG_ARCHIVE) $(DEPS_DIR)/lib/libavcodec.a $(DEPS_DIR)/lib/libswscale.a $(DEPS_DIR)/lib/libavutil.a $(DEPS_DIR)/lib/libswresample.a $(SDL2_ARCHIVE)

#-------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#-------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#-------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir)) \
			$(CURDIR)/forwarder \
			$(CURDIR)/return_helper

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))
BINFILES	:=	$(filter-out bootSound.btsnd,$(BINFILES)) forwarder_loader.rpx CafeXplorerReturnHelper.wps

#-------------------------------------------------------------------------------
# use CXX for linking C++ projects, CC for standard C
#-------------------------------------------------------------------------------
ifeq ($(strip $(CPPFILES)),)
#-------------------------------------------------------------------------------
	export LD	:=	$(CC)
#-------------------------------------------------------------------------------
else
#-------------------------------------------------------------------------------
	export LD	:=	$(CXX)
#-------------------------------------------------------------------------------
endif
#-------------------------------------------------------------------------------

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)

UNRAR_EMBEDDED	:=	arccmt blake2s_sse blake2sp cmdfilter cmdmix log crypt1 crypt2 crypt3 \
			crypt5 uowners ulinks hardlinks win32stm win32acl win32lnk recvol3 recvol5 \
			threadmisc uiconsole uicommon uisilent unpack15 unpack20 unpack30 unpack50 \
			unpack50frag coder suballoc model unpackinline unpack50mt
export OFILES_SRC	:=	$(filter-out $(addsuffix .o,$(UNRAR_EMBEDDED)),$(OFILES_SRC))
export OFILES 	:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD) -I$(DEPS_DIR)/include/SDL2 \
			-I$(DEVKITPRO)/portlibs/ppc/include/freetype2

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

TOOLS_REL	:=	tools
DEPS_LIB_REL	:=	deps/install/lib

.PHONY: $(BUILD) clean all

#-------------------------------------------------------------------------------
all: $(BUILD)

$(BUILD): deps
	@$(MAKE) -C forwarder DEVKITPRO=$(DEVKITPRO) DEVKITPPC=$(DEVKITPPC)
	@$(MAKE) -C return_helper DEVKITPRO=$(DEVKITPRO) DEVKITPPC=$(DEVKITPPC)
	@$(shell [ ! -d $(BUILD) ] && mkdir -p $(BUILD))
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

#-------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).wuhb $(TARGET).rpx $(TARGET).elf
	@$(MAKE) -C forwarder clean DEVKITPRO=$(DEVKITPRO) DEVKITPPC=$(DEVKITPPC)
	@$(MAKE) -C return_helper clean DEVKITPRO=$(DEVKITPRO) DEVKITPPC=$(DEVKITPPC)

#-------------------------------------------------------------------------------
else
TOOLS_REL	:=	../tools
DEPS_LIB_REL	:=	../deps/install/lib

.PHONY:	all

WUHBTOOL_LOCAL := $(firstword $(call wuhb_meta,tools/wuhbtool/wuhbtool.exe) $(call wuhb_meta,tools/wuhbtool/wuhbtool))
ifneq ($(strip $(WUHBTOOL_LOCAL)),)
export PATH := $(dir $(WUHBTOOL_LOCAL)):$(PATH)
endif

WUHB_HAS_BOOT_SOUND := $(shell wuhbtool --help 2>/dev/null | grep -c -- '--boot-sound')
APP_BOOT_SOUND := $(call wuhb_meta,$(WUHB_BOOT_SOUND))

ifeq ($(strip $(WUHB_HAS_BOOT_SOUND)),1)
ifneq ($(wildcard $(APP_BOOT_SOUND)),)
export APP_BOOT_SOUND
$(OUTPUT).wuhb : $(APP_BOOT_SOUND)
WUHB_OPTIONS += --boot-sound=$(APP_BOOT_SOUND)
endif
endif

.DEFAULT_GOAL	:=	all

DEPENDS	:=	$(OFILES:.o=.d)

NTFS_SRC	:=	$(abspath $(CURDIR)/..)/source/utils/ntfs
NTFS_BUILD	:=	ntfs
NTFS_CFILES	:=	$(notdir $(wildcard $(NTFS_SRC)/*.c))
NTFS_OFILES	:=	$(addprefix $(NTFS_BUILD)/,$(NTFS_CFILES:.c=.o))
NTFS_LIB	:=	$(NTFS_BUILD)/libntfs.a

OFILES	+=	$(NTFS_LIB)

$(NTFS_OFILES)	:	$(NTFS_BUILD)/%.o : $(NTFS_SRC)/%.c
	@mkdir -p $(NTFS_BUILD)
	$(SILENTMSG)	$(notdir $<)
	$(SILENTCMD)$(CC) -pipe -MMD -MP -MF $(NTFS_BUILD)/$*.d $(CFLAGS) -c $< -o $@ $(ERROR_FILTER)

$(NTFS_LIB)	:	$(NTFS_OFILES)

#-------------------------------------------------------------------------------
# main targets
#-------------------------------------------------------------------------------
all	:	$(OUTPUT).wuhb

$(OUTPUT).wuhb : $(OUTPUT).rpx
$(OUTPUT).rpx	:	$(OUTPUT).elf
$(OUTPUT).elf	:	$(OFILES) $(NATIVE_ARCHIVES) | check-native-ffmpeg

$(OFILES_SRC)	: $(HFILES_BIN)

#-------------------------------------------------------------------------------
%.ttf.o	%_ttf.h :	%.ttf
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

#-------------------------------------------------------------------------------
%.bdf.o	%_bdf.h :	%.bdf
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

#-------------------------------------------------------------------------------
%.tga.o	%_tga.h :	%.tga
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

#-------------------------------------------------------------------------------
%.h264.o	%_h264.h :	%.h264
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

#-------------------------------------------------------------------------------
%.rpx.o	%_rpx.h :	%.rpx
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

#-------------------------------------------------------------------------------
%.wps.o	%_wps.h :	%.wps
#-------------------------------------------------------------------------------
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS) $(NTFS_OFILES:.o=.d)

#-------------------------------------------------------------------------------
endif
#-------------------------------------------------------------------------------

.PHONY: deps check-native-ffmpeg

deps:
	@"$(DEVKIT_BASH)" $(TOOLS_REL)/build-deps.sh --config "$(DEVKITPRO)" "$(DEVKITPPC_TOOLS)" "$(WUT_ROOT)" "$(TMP)" "$(TEMP)" "$(TMPDIR)" ffmpeg sdl2

check-native-ffmpeg:
	@"$(DEVKIT_BASH)" $(TOOLS_REL)/check-native-ffmpeg.sh $(DEPS_LIB_REL)/libavformat.a "$(NM)" "$(AR)" "$(DEVKITPPC_TOOLS)" "$(DEVKITPRO)"

