#-------------------------------------------------------------------------------
.SUFFIXES:
#-------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)

#-------------------------------------------------------------------------------
# APP_NAME sets the long name of the application
# APP_SHORTNAME sets the short name of the application
# APP_AUTHOR sets the author of the application
#-------------------------------------------------------------------------------
APP_NAME		:= Cafe-Xplorer
APP_SHORTNAME	:= Cafe-Xplorer
APP_AUTHOR		:= SudoTronics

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
SOURCES		:=	source source/screens source/input source/utils source/utils/fatfs source/utils/unrar source/filemanager source/video source/audio
DATA		:=	data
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
LDFLAGS	=	$(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map)

LIBS	:=	-lrpxloader -lmocha -lSDL2_mixer -lmpg123 -lmodplug -logg -lavformat -lavcodec -lavfilter -lswscale -lavutil -lswresample -lm -lSDL2_image -lwebp -lSDL2 -lSDL2_ttf -lmupdf -lmupdf-third -lfreetype -lharfbuzz -lfreetype -lpng -lbz2 -lbrotlidec -lbrotlicommon -lz -lwut

#-------------------------------------------------------------------------------
# list of directories containing libraries, this must be the top level
# containing include and lib
#-------------------------------------------------------------------------------
WUMS_ROOT := $(DEVKITPRO)/wums
LIBDIRS	:= $(PORTLIBS) $(WUT_ROOT) $(WUT_ROOT)/usr $(WUMS_ROOT)

#-------------------------------------------------------------------------------
# no real need to edit anything past this point unless you need to add additional
# rules for different file extensions
#-------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#-------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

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
			-I$(CURDIR)/$(BUILD) -I$(DEVKITPRO)/portlibs/wiiu/include/SDL2 \
			-I$(DEVKITPRO)/portlibs/ppc/include/freetype2

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

#-------------------------------------------------------------------------------
# wuhb packaging
#-------------------------------------------------------------------------------
WUHB_ICON := meta/iconTex.tga
WUHB_TV_SPLASH := meta/bootTvTex.tga
WUHB_DRC_SPLASH := meta/bootDrcTex.tga

export APP_ICON := $(TOPDIR)/$(WUHB_ICON)
export APP_TV_SPLASH := $(TOPDIR)/$(WUHB_TV_SPLASH)
export APP_DRC_SPLASH := $(TOPDIR)/$(WUHB_DRC_SPLASH)

.PHONY: $(BUILD) clean all

#-------------------------------------------------------------------------------
all: $(BUILD)

$(BUILD):
	@$(shell [ ! -d $(BUILD) ] && mkdir -p $(BUILD))
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

#-------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).wuhb $(TARGET).rpx $(TARGET).elf

#-------------------------------------------------------------------------------
else
.PHONY:	all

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
$(OUTPUT).elf	:	$(OFILES)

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

-include $(DEPENDS) $(NTFS_OFILES:.o=.d)

#-------------------------------------------------------------------------------
endif
#-------------------------------------------------------------------------------
