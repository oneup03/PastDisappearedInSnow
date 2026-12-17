# cpu_fuzz: checks ../runtime/rt_cpu.c against LakeSnes's 65816 interpreter, on the PC.
#
#   make cpu_fuzz && ./cpu_fuzz           exact build (RT_CPU_EXACT): single, interrupts, programs
#   make check                            every build, sanitizers included
#   make CORE=/path/to/rt_cpu.c ...       check another core
#
# cpu_fuzz_lazy is rt_cpu.c without RT_CPU_EXACT, where clocks is only looked at on jumps,
# calls, returns and taken branches: it runs the programs only. The _asan builds add
# -fsanitize=address,undefined.

ROOT := ../../..
REF_DIR := $(ROOT)/snesrecomp/runner/src/snes
CORE ?= ../runtime/rt_cpu.c
CC := gcc
INCLUDES := -I../runtime -I../compat -I$(REF_DIR)
CFLAGS := -std=c11 -O1 -g -MMD -MP $(INCLUDES) $(EXTRA)
WARN := -Wall -Wextra
SAN := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
OUT := build
# rt_cpu.c is one function with 1,024 computed jumps. With the sanitizers gcc needs over 4.7 GB for
# it at -O1 and 1.4 GB at -O0, so that one isn't optimised, and nothing here builds in parallel.
CORE_SAN := $(SAN) -O0 -g1
.NOTPARALLEL:

# The whole runtime on the PC, to compare with the PC version and count its work:
#   make run && ./run ../../.. zen en 26000 --hash
# and to check the picture against snesrecomp's renderer, which the PC version uses:
#   mkdir -p build/wrong && ./run ../../.. zen en 220000 --picture build/wrong
SRC_FILES := bsx_hle.c text.c font.c pacing.c script.c art.c endings.c title.c audio.c audio_cues.c loop_clean.c
RUN_FLAGS := -std=gnu11 -O2 -g1 -w -ffunction-sections -fsigned-char -fno-strict-aliasing -MMD -MP -I. -I../compat -I../runtime -I$(ROOT)/src \
             -I$(ROOT)/minimp3 -I$(ROOT)/qoa
RUN_OBJS := $(patsubst %.c,$(OUT)/run/%.o,$(notdir $(wildcard ../runtime/*.c ../runtime/host/*.c)) $(SRC_FILES) check_picture.c reference_stubs.c host_sound.c) \
            $(OUT)/run/reference.o $(OUT)/run/ref_ppu.o
vpath %.c ../runtime ../runtime/host $(ROOT)/src

PROGRAMS := cpu_fuzz cpu_fuzz_asan cpu_fuzz_lazy cpu_fuzz_lazy_asan
HEADERS := ../runtime/rt_cpu.h ../compat/types.h

all: $(PROGRAMS)

$(OUT):
	mkdir -p $(OUT)

# Rebuilt when CORE or EXTRA change.
$(OUT)/config: FORCE | $(OUT)
	@echo '$(CORE) $(EXTRA)' | cmp -s - $@ || echo '$(CORE) $(EXTRA)' > $@

-include $(wildcard $(OUT)/*.d)

# The reference is built as it is, without warnings.
$(OUT)/ref.o: $(REF_DIR)/interp816.c $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) -w -c $< -o $@
$(OUT)/ref_asan.o: $(REF_DIR)/interp816.c $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -w -c $< -o $@

$(OUT)/core.o: $(CORE) $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) -g1 $(WARN) -DRT_CPU_EXACT -c $(CORE) -o $@
$(OUT)/core_asan.o: $(CORE) $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) $(CORE_SAN) -DRT_CPU_EXACT -c $(CORE) -o $@
$(OUT)/core_lazy.o: $(CORE) $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) -g1 $(WARN) -c $(CORE) -o $@
$(OUT)/core_lazy_asan.o: $(CORE) $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) $(CORE_SAN) -c $(CORE) -o $@

$(OUT)/fuzz.o: cpu_fuzz.c $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) -DRT_CPU_EXACT -c $< -o $@
$(OUT)/fuzz_asan.o: cpu_fuzz.c $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) $(SAN) -DRT_CPU_EXACT -c $< -o $@
$(OUT)/fuzz_lazy.o: cpu_fuzz.c $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) -c $< -o $@
$(OUT)/fuzz_lazy_asan.o: cpu_fuzz.c $(HEADERS) $(OUT)/config | $(OUT)
	$(CC) $(CFLAGS) $(WARN) $(SAN) -c $< -o $@

cpu_fuzz: $(OUT)/fuzz.o $(OUT)/core.o $(OUT)/ref.o
	$(CC) $^ -o $@
cpu_fuzz_asan: $(OUT)/fuzz_asan.o $(OUT)/core_asan.o $(OUT)/ref_asan.o
	$(CC) $(SAN) $^ -o $@
cpu_fuzz_lazy: $(OUT)/fuzz_lazy.o $(OUT)/core_lazy.o $(OUT)/ref.o
	$(CC) $^ -o $@
cpu_fuzz_lazy_asan: $(OUT)/fuzz_lazy_asan.o $(OUT)/core_lazy_asan.o $(OUT)/ref_asan.o
	$(CC) $(SAN) $^ -o $@

# snesrecomp's renderer, with its own headers. (Both sides have a g_snes.)
$(OUT)/run/reference.o: reference.c reference.h
	@mkdir -p $(OUT)/run
	$(CC) -std=gnu11 -O2 -w -Dg_snes=g_reference_snes -I$(REF_DIR)/.. -c $< -o $@
$(OUT)/run/ref_ppu.o: $(REF_DIR)/ppu.c
	@mkdir -p $(OUT)/run
	$(CC) -std=gnu11 -O2 -w -Dg_snes=g_reference_snes -I$(REF_DIR)/.. -I$(REF_DIR) -c $< -o $@
$(OUT)/run/%.o: %.c
	@mkdir -p $(OUT)/run
	$(CC) $(RUN_FLAGS) -c $< -o $@
run: $(RUN_OBJS)
	$(CC) $^ -Wl,--gc-sections -lm -o $@
# (it has runtime/touch.c in it)
check_touch: $(OUT)/run/check_touch.o $(filter-out %/run.o %/touch.o,$(RUN_OBJS))
	$(CC) $^ -Wl,--gc-sections -lm -o $@
$(OUT)/run/check_touch.o: ../runtime/touch.c
-include $(wildcard $(OUT)/run/*.d)

# The sanitizer builds are slower, so they run fewer tests.
check: all
	./cpu_fuzz
	./cpu_fuzz_lazy
	./cpu_fuzz_asan --count 40 --programs 3000
	./cpu_fuzz_lazy_asan --programs 3000

clean:
	rm -rf $(OUT) $(PROGRAMS) run

FORCE:

.PHONY: all check clean FORCE
