# Nintendo 3DS build (devkitARM + libctru). For now it builds a speed test, not the game.
#
#   export DEVKITPRO=/opt/devkitpro DEVKITARM=$DEVKITPRO/devkitARM
#   make            build/PastVanishedSnow-speedtest.3dsx (SMDH embedded)
#   make cia        build/PastVanishedSnow-speedtest.cia (makerom, bannertool)
#   make dist       build/PastVanishedSnow-speedtest-3ds.zip, the SD card's layout
#
# The program holds no game data: it reads the player's own images/zen.sfc from
# sdmc:/3ds/PastVanishedSnow/. Everything made goes under build/.
#
# Knobs:
#   OPT=-O3                  the optimisation (default -O2)
#   RT_CPU_OPT=-O3           runtime/rt_cpu.c alone (default: OPT)
#   EXTRA_CFLAGS=...         added to every file
#   TAG=x                    a test build beside the others: its own objects, file names,
#                            HOME Menu title, UniqueId and result files (speedtest-x.txt)
#   RT_STUB=<dir>            build the app shell against <dir>/*.c instead of runtime/,
#                            compat/ and src/ (for testing the shell alone)
# The commit and the flags are in the binary and at the top of its report.

ifeq ($(strip $(DEVKITPRO)),)
$(error DEVKITPRO not set. export DEVKITPRO=/opt/devkitpro DEVKITARM=$$DEVKITPRO/devkitARM)
endif
DEVKITARM ?= $(DEVKITPRO)/devkitARM
CTRULIB   ?= $(DEVKITPRO)/libctru
TOOLS     := $(DEVKITPRO)/tools/bin

CC         := $(DEVKITARM)/bin/arm-none-eabi-gcc
_3DSXTOOL  := $(TOOLS)/3dsxtool
SMDHTOOL   := $(TOOLS)/smdhtool
# (not devkitPro packages: on the PATH, in $(TOOLS), or given)
MAKEROM    ?= $(shell command -v makerom 2>/dev/null || echo $(TOOLS)/makerom)
BANNERTOOL ?= $(shell command -v bannertool 2>/dev/null || echo $(TOOLS)/bannertool)

TOP := ../..
SRC := $(TOP)/src

OPT ?= -O2
ifeq ($(origin RT_CPU_OPT),undefined)
RT_CPU_OPT := $(OPT)
endif

override TAG := $(strip $(TAG))
ifneq ($(words $(subst /, ,$(TAG))),$(if $(TAG),1,0))
$(error TAG=$(TAG): one word, no slashes)
endif

OUT := build
ifeq ($(TAG),)
SUFFIX          :=
APP_TITLE       := PastVanishedSnow speed test
APP_DESCRIPTION := Old 3DS speed test. Needs your own images/zen.sfc
# Not used by the owner's other ports (SRB2 0xF5B22/0xF5B2A, their tagged builds
# 0xF6000-0xF7FFF, the N64 recomps 0x5A2xx, 0xF0D58 and others).
CIA_UNIQUEID    := 0xF5E57
CIA_TITLE       := PVSspeed
else
SUFFIX          := -$(TAG)
APP_TITLE       := PVS speed test $(TAG)
APP_DESCRIPTION := Test build $(TAG) ($(strip $(OPT)), rt_cpu $(strip $(RT_CPU_OPT)))
# 0xF8000-0xF8FFF from the tag's checksum, or CIA_UNIQUEID=0x...
ifeq ($(origin CIA_UNIQUEID),undefined)
CIA_UNIQUEID    := $(shell printf '0x%05X' $$(( 0xF8000 + $$(printf '%s' '$(TAG)' | cksum | cut -d' ' -f1) % 4096 )))
endif
CIA_TITLE       := $(shell printf '%.8s' 'PVS$(TAG)')
endif
APP_AUTHOR := PastVanishedSnow contributors
TARGET     := PastVanishedSnow-speedtest$(SUFFIX)
OBJDIR     := $(OUT)/obj$(SUFFIX)

# --- sources -------------------------------------------------------------------------
SRC_FILES := bsx_hle.c text.c font.c pacing.c script.c art.c endings.c title.c
APP_C     := $(sort $(wildcard source/*.c))
ifeq ($(strip $(RT_STUB)),)
LOCAL_C   := $(APP_C) $(sort $(wildcard runtime/*.c compat/*.c))
REPO_C    := $(addprefix $(SRC)/,$(SRC_FILES))
STUB_C    :=
else
LOCAL_C   := $(APP_C)
REPO_C    :=
STUB_C    := $(sort $(wildcard $(RT_STUB)/*.c))
endif
OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(LOCAL_C)) \
        $(patsubst $(SRC)/%.c,$(OBJDIR)/src/%.o,$(REPO_C)) \
        $(patsubst $(RT_STUB)/%.c,$(OBJDIR)/stub/%.o,$(STUB_C))

# --- flags ---------------------------------------------------------------------------
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

# -fsigned-char: src/ is written on x86, where char is signed.
# NDEBUG: a release build, timed as one.
# FILE_OPT is OPT except for rt_cpu.c (below).
FILE_OPT = $(OPT)
CFLAGS = $(ARCH) -mword-relocations -ffunction-sections -fdata-sections \
         $(FILE_OPT) -g -std=gnu11 -fno-strict-aliasing -fsigned-char -Wall \
         -Icompat -Iruntime -I$(SRC) -I$(OBJDIR) -I$(CTRULIB)/include \
         -D__3DS__ -DNDEBUG $(EXTRA_CFLAGS)
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(OBJDIR)/$(TARGET).map
LIBS    := -L$(CTRULIB)/lib -lctru -lm

$(OBJDIR)/runtime/rt_cpu.o: FILE_OPT := $(RT_CPU_OPT)
# The app's own files are held to -Wextra too.
$(patsubst %.c,$(OBJDIR)/%.o,$(APP_C)): CFLAGS += -Wextra

.PHONY: all cia dist clean deploy-azahar FORCE
all: $(OUT)/$(TARGET).3dsx

# flags.txt: the flags that differ between builds. Rewritten only when they change, and
# every object depends on it, so a build never mixes objects made with other flags.
# buildinfo.h: those and the commit, for the report; only main.c reads it, so a new commit
# rebuilds main.o alone (rt_cpu.c takes about a minute).
FLAGS_TXT   := $(OBJDIR)/flags.txt
BUILDINFO_H := $(OBJDIR)/buildinfo.h
BUILD_FLAGS  = $(strip $(OPT) $(EXTRA_CFLAGS)) (rt_cpu.c $(strip $(RT_CPU_OPT)))$(if $(RT_STUB), with a stub runtime)
cstr = $(subst ",\",$(subst \,\\,$(1)))

$(FLAGS_TXT): FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(BUILD_FLAGS)' '$(TAG)' '$(RT_STUB)' > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

$(BUILDINFO_H): FORCE
	@mkdir -p $(dir $@)
	@commit=$$(git -C $(TOP) rev-parse --short=10 HEAD 2>/dev/null || echo unknown); \
	 git -C $(TOP) diff --quiet HEAD -- 2>/dev/null || commit="$$commit+changes"; \
	 printf '#define PVS_BUILD_COMMIT "%s"\n#define PVS_BUILD_TAG "%s"\n#define PVS_BUILD_FLAGS "%s"\n#define PVS_BUILD_GCC "%s"\n' \
	    "$$commit" '$(TAG)' '$(call cstr,$(BUILD_FLAGS))' "$$($(CC) -dumpversion)" > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

FORCE:

$(OBJS): $(FLAGS_TXT)
$(OBJDIR)/source/main.o: $(BUILDINFO_H)

$(OBJDIR)/src/%.o: $(SRC)/%.c
	@mkdir -p $(dir $@)
	$(CC) -MMD -MP $(CFLAGS) -c -o $@ $<

$(OBJDIR)/stub/%.o: $(RT_STUB)/%.c
	@mkdir -p $(dir $@)
	$(CC) -MMD -MP $(CFLAGS) -c -o $@ $<

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) -MMD -MP $(CFLAGS) -c -o $@ $<

$(OBJDIR)/$(TARGET).elf: $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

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
APP_DIR  := $(DIST_DIR)/3ds/PastVanishedSnow$(SUFFIX)
dist: $(OUT)/$(TARGET).3dsx
	@rm -rf $(DIST_DIR) && mkdir -p $(DATA_DIR) $(APP_DIR)
	cp $(OUT)/$(TARGET).3dsx $(APP_DIR)/PastVanishedSnow$(SUFFIX).3dsx
	cp tools/README.txt $(DATA_DIR)/README.txt
	cp $(TOP)/LICENSE $(DATA_DIR)/LICENSE.txt
	@cd $(TOP) && git ls-files -z translation assets/fonts | \
	    xargs -0 -I{} sh -c 'mkdir -p "platform/3ds/$(DATA_DIR)/$$(dirname "{}")" && cp "{}" "platform/3ds/$(DATA_DIR)/{}"'
	@test -d $(DATA_DIR)/translation/en && test -d $(DATA_DIR)/assets/fonts || { echo "dist: translation/ or assets/fonts/ missing" >&2; exit 1; }
	@if find $(DIST_DIR) \( -name '*.sfc' -o -name '*.bs' -o -name images -o -name inputs -o -name audio \) | grep -q .; then \
	    echo "dist: game data found in $(DIST_DIR)" >&2; exit 1; fi
	cd $(DIST_DIR) && rm -f ../../$(TARGET)-3ds.zip && zip -qr ../../$(TARGET)-3ds.zip 3ds
	@echo "$(OUT)/$(TARGET)-3ds.zip"

# --- Azahar (flatpak) ---------------------------------------------------------------
AZAHAR_SD := $(HOME)/.var/app/org.azahar_emu.Azahar/data/azahar-emu/sdmc
deploy-azahar: $(OUT)/$(TARGET).3dsx
	@test -d "$(AZAHAR_SD)" || { echo "no Azahar SD card at $(AZAHAR_SD)" >&2; exit 1; }
	mkdir -p $(AZAHAR_SD)/3ds/PastVanishedSnow
	cp $(OUT)/$(TARGET).3dsx $(AZAHAR_SD)/3ds/PastVanishedSnow/

clean:
	rm -rf $(OBJDIR) $(OUT)/$(TARGET).3dsx $(OUT)/$(TARGET).cia $(OUT)/$(TARGET)-3ds.zip

-include $(OBJS:.o=.d)
