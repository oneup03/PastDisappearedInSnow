# Nintendo 3DS build (devkitARM, libctru, citro3d).
#
#   export DEVKITPRO=/opt/devkitpro DEVKITARM=$DEVKITPRO/devkitARM
#   make            build/PastVanishedSnow.3dsx (SMDH embedded)
#   make cia        build/PastVanishedSnow.cia (makerom, bannertool)
#   make dist       build/PastVanishedSnow-3ds.zip, the SD card's layout
#   make check      build/PastVanishedSnow-check.3dsx: compares the GPU's pictures with the CPU's
#   make steps      build/PastVanishedSnow-steps.3dsx: finds what a console's GPU won't do
#
# The program holds no game data: it reads the player's own images/*.sfc from
# sdmc:/3ds/PastVanishedSnow/. Everything made goes under build/.

ifeq ($(strip $(DEVKITPRO)),)
$(error DEVKITPRO not set. export DEVKITPRO=/opt/devkitpro DEVKITARM=$$DEVKITPRO/devkitARM)
endif
DEVKITARM ?= $(DEVKITPRO)/devkitARM
CTRULIB   ?= $(DEVKITPRO)/libctru
TOOLS     := $(DEVKITPRO)/tools/bin

CC         := $(DEVKITARM)/bin/arm-none-eabi-gcc
_3DSXTOOL  := $(TOOLS)/3dsxtool
SMDHTOOL   := $(TOOLS)/smdhtool
PICASSO    := $(TOOLS)/picasso
BIN2S      := $(TOOLS)/bin2s
# (not devkitPro packages: on the PATH, in $(TOOLS), or given)
MAKEROM    ?= $(shell command -v makerom 2>/dev/null || echo $(TOOLS)/makerom)
BANNERTOOL ?= $(shell command -v bannertool 2>/dev/null || echo $(TOOLS)/bannertool)

TOP := ../..
SRC := $(TOP)/src

OUT := build
APP_TITLE       := PastVanishedSnow
APP_DESCRIPTION := BS Tantei Club: Yuki ni Kieta Kako
APP_AUTHOR      := PastVanishedSnow contributors
CIA_UNIQUEID    := 0xF5E57
CIA_TITLE       := PVSnow
TARGET := PastVanishedSnow
OBJDIR := $(OUT)/obj

# --- sources -------------------------------------------------------------------------
SRC_FILES := bsx_hle.c text.c font.c pacing.c script.c art.c endings.c title.c audio.c audio_cues.c loop_clean.c
LOCAL_C   := $(sort $(wildcard runtime/*.c))
APP_C     := $(sort $(wildcard source/*.c))
SHARED    := $(patsubst %.c,$(OBJDIR)/%.o,$(LOCAL_C)) $(patsubst %.c,$(OBJDIR)/src/%.o,$(SRC_FILES)) \
             $(OBJDIR)/source/video.o $(OBJDIR)/source/sound.o \
             $(OBJDIR)/source/files.o $(OBJDIR)/picture_shbin.o
OBJS      := $(SHARED) $(OBJDIR)/source/main.o $(OBJDIR)/source/saves.o
CHECK_OBJS := $(SHARED) $(OBJDIR)/tests/check_gpu.o

# --- flags ---------------------------------------------------------------------------
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

# -fsigned-char: src/ is written on x86, where char is signed.
CFLAGS = $(ARCH) -mword-relocations -ffunction-sections -fdata-sections \
         -O2 -g -std=gnu11 -fno-strict-aliasing -fsigned-char -Wall \
         -Icompat -Iruntime -I$(SRC) -Isource -I$(OBJDIR) -I$(TOP)/minimp3 -I$(TOP)/qoa \
         -Iopendsp/library/include -I$(CTRULIB)/include \
         -D__3DS__ -DNDEBUG
LDFLAGS = -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections -Wl,--wrap=fopen -Wl,-Map,$(OBJDIR)/$(notdir $@).map
OPENDSP := opendsp/library/lib/libopendsp.a
LIBS    := $(OPENDSP) -L$(CTRULIB)/lib -lcitro3d -lctru -lm

# The app's own files are held to -Wextra too.
$(patsubst %.c,$(OBJDIR)/%.o,$(APP_C) $(LOCAL_C)): CFLAGS += -Wextra -Wno-missing-field-initializers

.PHONY: all cia dist check steps clean
all: $(OUT)/$(TARGET).3dsx

$(OBJDIR)/picture_shbin.o: source/picture.v.pica
	@mkdir -p $(dir $@)
	$(PICASSO) -o $(OBJDIR)/picture.shbin $<
	python3 tests/check_shader.py $(OBJDIR)/picture.shbin
	$(BIN2S) -H $(OBJDIR)/picture_shbin.h $(OBJDIR)/picture.shbin | $(CC) -x assembler-with-cpp $(ARCH) -c - -o $@
$(OBJDIR)/source/video.o: $(OBJDIR)/picture_shbin.o
# Whenever anything else is, so that the time it was built, in log.txt, is right.
$(OBJDIR)/source/main.o: $(SHARED) $(OBJDIR)/source/saves.o

$(OBJDIR)/src/%.o: $(SRC)/%.c
	@mkdir -p $(dir $@)
	$(CC) -MMD -MP $(CFLAGS) -c -o $@ $<

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) -MMD -MP $(CFLAGS) -c -o $@ $<

# Only its firmware for the DSP, not its music decoders.
$(OPENDSP):
	$(MAKE) -C opendsp/library DEVKITPRO=$(DEVKITPRO) CODEC_BANKS= lib/libopendsp.a

$(OBJDIR)/$(TARGET).elf: $(OBJS) $(OPENDSP)
	$(CC) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

check: $(OUT)/$(TARGET)-check.3dsx
$(OUT)/$(TARGET)-check.3dsx: $(CHECK_OBJS) $(OPENDSP)
	$(CC) $(LDFLAGS) $(CHECK_OBJS) $(LIBS) -o $(OBJDIR)/check.elf
	$(_3DSXTOOL) $(OBJDIR)/check.elf $@

# (it has source/video.c in it)
STEPS_OBJS := $(filter-out $(OBJDIR)/source/video.o,$(SHARED)) $(OBJDIR)/gpu_steps_shbin.o $(OBJDIR)/tests/gpu_steps.o
$(OBJDIR)/gpu_steps_shbin.o: tests/gpu_steps.v.pica
	@mkdir -p $(dir $@)
	$(PICASSO) -o $(OBJDIR)/gpu_steps.shbin $<
	python3 tests/check_shader.py $(OBJDIR)/gpu_steps.shbin
	$(BIN2S) -H $(OBJDIR)/gpu_steps_shbin.h $(OBJDIR)/gpu_steps.shbin | $(CC) -x assembler-with-cpp $(ARCH) -c - -o $@
$(OBJDIR)/tests/gpu_steps.o: source/video.c $(OBJDIR)/gpu_steps_shbin.o $(OBJDIR)/picture_shbin.o
steps: $(OUT)/$(TARGET)-steps.3dsx
$(OUT)/$(TARGET)-steps.3dsx: $(STEPS_OBJS) $(OPENDSP)
	$(CC) $(LDFLAGS) $(STEPS_OBJS) $(LIBS) -o $(OBJDIR)/steps.elf
	$(_3DSXTOOL) $(OBJDIR)/steps.elf $@

$(OBJDIR)/$(TARGET).smdh: cia/icon.png Makefile
	@mkdir -p $(dir $@)
	$(SMDHTOOL) --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" cia/icon.png $@

$(OUT)/$(TARGET).3dsx: $(OBJDIR)/$(TARGET).elf $(OBJDIR)/$(TARGET).smdh
	$(_3DSXTOOL) $< $@ --smdh=$(OBJDIR)/$(TARGET).smdh

# --- CIA ---------------------------------------------------------------------------
# The banner's sound is made here (silence): the repo ignores *.wav.
CIA_SMDH := $(OBJDIR)/$(TARGET)-cia.smdh
BANNER   := $(OBJDIR)/banner.bnr

$(OBJDIR)/banner.wav: tools/silent_wav.sh
	@mkdir -p $(dir $@)
	sh tools/silent_wav.sh $@

$(BANNER): cia/banner.png $(OBJDIR)/banner.wav
	$(BANNERTOOL) makebanner -i cia/banner.png -a $(OBJDIR)/banner.wav -o $@

$(CIA_SMDH): cia/icon.png Makefile
	@mkdir -p $(dir $@)
	$(BANNERTOOL) makesmdh -s "$(APP_TITLE)" -l "$(APP_DESCRIPTION)" -p "$(APP_AUTHOR)" \
	    -i cia/icon.png -f "visible,recordusage" -o $@

$(OUT)/$(TARGET).cia: $(OBJDIR)/$(TARGET).elf $(CIA_SMDH) $(BANNER) cia/PastVanishedSnow.rsf
	$(MAKEROM) -f cia -o $@ -elf $< -rsf cia/PastVanishedSnow.rsf -icon $(CIA_SMDH) -banner $(BANNER) \
	    -exefslogo -target t -DAPP_UNIQUE_ID=$(CIA_UNIQUEID) -DAPP_RSF_TITLE="$(CIA_TITLE)"
	@echo "$@: UniqueId $(CIA_UNIQUEID), title \"$(APP_TITLE)\""

cia: $(OUT)/$(TARGET).cia

# --- SD card zip -------------------------------------------------------------------
# The Homebrew Launcher lists a folder's .3dsx only when it has the folder's name. Only
# files git tracks are copied from translation/ and assets/fonts/; never images/, inputs/
# or audio/, which hold the player's own game.
DIST_DIR := $(OBJDIR)/dist
DATA_DIR := $(DIST_DIR)/3ds/PastVanishedSnow
dist: $(OUT)/$(TARGET).3dsx
	@rm -rf $(DIST_DIR) && mkdir -p $(DATA_DIR)
	cp $(OUT)/$(TARGET).3dsx $(DATA_DIR)/$(TARGET).3dsx
	cp tools/README.txt $(DATA_DIR)/README.txt
	cp $(TOP)/LICENSE $(DATA_DIR)/LICENSE.txt
	mkdir -p $(DATA_DIR)/licenses
	cp opendsp/LICENSE $(DATA_DIR)/licenses/OpenDSP.txt
	cp $(TOP)/qoa/LICENSE $(DATA_DIR)/licenses/QOA.txt
	@cd $(TOP) && git ls-files -z translation assets/fonts | \
	    xargs -0 -I{} sh -c 'mkdir -p "platform/3ds/$(DATA_DIR)/$$(dirname "{}")" && cp "{}" "platform/3ds/$(DATA_DIR)/{}"'
	@test -d $(DATA_DIR)/translation/en && test -d $(DATA_DIR)/assets/fonts || { echo "dist: translation/ or assets/fonts/ missing" >&2; exit 1; }
	@if find $(DIST_DIR) \( -name '*.sfc' -o -name '*.bs' -o -name images -o -name inputs -o -name audio \) | grep -q .; then \
	    echo "dist: game data found in $(DIST_DIR)" >&2; exit 1; fi
	cd $(DIST_DIR) && rm -f ../../$(TARGET)-3ds.zip && zip -qr ../../$(TARGET)-3ds.zip 3ds
	@echo "$(OUT)/$(TARGET)-3ds.zip"

clean:
	rm -rf $(OUT)

-include $(OBJS:.o=.d) $(CHECK_OBJS:.o=.d)
