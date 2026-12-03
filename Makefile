.DEFAULT_GOAL := all

CC      = clang --target=aarch64-none-elf
CFLAGS  = -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
          -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections \
          -mgeneral-regs-only -mstrict-align -Wall -Wextra -Werror -Wno-unused-parameter
LD      = ld.lld
OBJCOPY = llvm-objcopy
OUT     ?= out
RAMOOPS_LOG ?= 1
GPU_BRINGUP ?= 0
AUDIO_BRINGUP ?= 1
# Reading the AFE registers (0x11210000) needs the AUDIO power domain up; the
# MT6789 SPM control word (0x358) and its done-bit (0x16c/0x170 bit 22) are now
# measured, so audio_power_on() powers the domain and this reads the AFE only
# after the done-bit acked (see AUDIO.md).
AUDIO_AFE_READ ?= 1
# Step 3 (AUDIO.md §8.1): fill the AFE SRAM ring and run a 1 kHz sine through DL3.
AUDIO_TONE ?= 0
# Step 4 (AUDIO.md §8.4): power the MT6366 codec itself over pwrap (clock
# buffer, AUDGLB, CLKSQ, NCP, cap-less LDOs, ZCD, LO driver, DAC, MTKAIF).
AUDIO_CODEC ?= 1
# Step 5 (AUDIO.md §8.5): bring the two AW87xxx speaker amplifiers up on i2c8
# (soft reset + the "Music" profile read back from the live chips).
AUDIO_AMP ?= 1
# how long the step-3 tone is held after it starts, so it can be heard
AUDIO_TONE_HOLD_MS ?= 0
PANEL_DEMO ?= 0
PANEL_HOLD ?= 1
XNU_PAYLOAD ?= 0
PSCI_RESET_TIMER ?= 0
XNU_KERNEL ?=
XNU_RAMDISK ?=
XNU_CMDLINE ?= debug=0xc serial=3 keepsyms=1 kl7ufs=1 launchd_unsecure_cache=1 ufsrw=1 var_store=1 kl7log=1 kl7logsecs=2 ustacks=SpringBoard,backboardd,lsd,iconservicesagen,PosterBoard,cfprefsd,installd ustacks_at=40 ustacks_ms=20000 ustacks_count=20 ustacks_tname=*
XNU_DRAM ?= 0x140000000,0xffeff000
DT_BUILD ?= 1
D22AP_ADT ?= research/ipsw-x/d22ap.adt

CFLAGS += -DRAMOOPS_LOG=$(RAMOOPS_LOG) -DXNU_PAYLOAD=$(XNU_PAYLOAD) \
          -DPSCI_RESET_TIMER=$(PSCI_RESET_TIMER) \
          -DGPU_BRINGUP=$(GPU_BRINGUP) -DAUDIO_BRINGUP=$(AUDIO_BRINGUP) \
          -DAUDIO_AFE_READ=$(AUDIO_AFE_READ) -DAUDIO_TONE=$(AUDIO_TONE) \
          -DAUDIO_TONE_HOLD_MS=$(AUDIO_TONE_HOLD_MS) \
          -DAUDIO_CODEC=$(AUDIO_CODEC) -DAUDIO_AMP=$(AUDIO_AMP) \
          -DPANEL_DEMO=$(PANEL_DEMO) \
          -DPANEL_HOLD=$(PANEL_HOLD) -DDT_BUILD=$(DT_BUILD)
ifdef WDT_DISABLE_AT_HANDOFF
CFLAGS += -DWDT_DISABLE_AT_HANDOFF=$(WDT_DISABLE_AT_HANDOFF)
endif
ifdef WDT_TIMEOUT_AT_HANDOFF
CFLAGS += -DWDT_TIMEOUT_AT_HANDOFF=$(WDT_TIMEOUT_AT_HANDOFF)
endif

# The objects below only list sources as prerequisites, so changing a knob
# (AUDIO_CODEC=0, AUDIO_TONE_HOLD_MS=15000, ...) used to be silently ignored:
# make said "Nothing to be done" and the harness flashed the previous image.
# The stamp holds the exact CFLAGS of the last build and is rebuilt (and so
# forces every object to rebuild) whenever they differ.
$(OUT)/.cflags: FORCE | $(OUT)
	@echo '$(CFLAGS)' | cmp -s - $@ || echo '$(CFLAGS)' > $@
FORCE:

ifeq ($(XNU_PAYLOAD),1)
$(OUT)/ramdisk.cpio: $(OUT)/xnu_payload.bin tools/mkramdisk.py | $(OUT)
	python3 tools/mkramdisk.py $@ $(OUT)/xnu_payload.bin --xnu

ifeq ($(strip $(XNU_KERNEL)),)
$(OUT)/xnu_payload.bin: | $(OUT)
	@echo "error: XNU_PAYLOAD=1 requires XNU_KERNEL=/path/to/arm64 Mach-O kernelcache" >&2
	@exit 2
else ifeq ($(DT_BUILD),1)
# The device tree is built by the shim at boot; the payload carries no ADT.
$(OUT)/xnu_payload.bin: $(XNU_KERNEL) tools/mkpayload_xnu.py Makefile | $(OUT)
	python3 tools/mkpayload_xnu.py "$(XNU_KERNEL)" --dram "$(XNU_DRAM)" $@ --cmdline "$(XNU_CMDLINE)" $(if $(strip $(XNU_RAMDISK)),--ramdisk "$(XNU_RAMDISK)")
else
$(OUT)/kl7.adt: tools/mkadt_kl7.py tools/adt.py fdt.dtb | $(OUT)
	python3 tools/mkadt_kl7.py $@ --dtb fdt.dtb --product-adt "$(D22AP_ADT)"

$(OUT)/xnu_payload.bin: $(XNU_KERNEL) $(OUT)/kl7.adt tools/mkpayload_xnu.py tools/adt.py Makefile | $(OUT)
	python3 tools/mkpayload_xnu.py "$(XNU_KERNEL)" --adt $(OUT)/kl7.adt $@ --cmdline "$(XNU_CMDLINE)" $(if $(strip $(XNU_RAMDISK)),--ramdisk "$(XNU_RAMDISK)")
endif
else
$(OUT)/ramdisk.cpio: $(OUT)/payload.bin tools/mkramdisk.py | $(OUT)
	python3 tools/mkramdisk.py $@ $(OUT)/payload.bin

$(OUT)/payload.o: src/handoff_test.S | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/payload.elf: $(OUT)/payload.o payload.ld
	$(LD) --gc-sections -nostdlib -T payload.ld -o $@ $(OUT)/payload.o
$(OUT)/payload.bin: $(OUT)/payload.elf
	$(OBJCOPY) -O binary $< $@
endif

all: $(OUT)/shim_b.img $(OUT)/shim_raw_b.img

$(OUT)/start.o $(OUT)/vectors.o $(OUT)/handoff.o $(OUT)/main.o \
$(OUT)/dtbuild.o $(OUT)/fdt.o $(OUT)/gpu.o $(OUT)/console.o \
$(OUT)/memmap.o $(OUT)/loader.o $(OUT)/xnu_payload.o: $(OUT)/.cflags

$(OUT)/start.o: src/start.S | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/vectors.o: src/vectors.S | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/handoff.o: src/handoff.S | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/main.o: src/main.c src/console.h src/memmap.h src/loader.h src/xnu_payload.h src/dtbuild.h src/log.h src/gpu.h src/audio.h src/fdt.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/dtbuild.o: src/dtbuild.c src/dtbuild.h src/dt_identity.h src/loader.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/fdt.o: src/fdt.c src/fdt.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/gpu.o: src/gpu.c src/gpu.h src/fdt.h src/log.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/audio.o: src/audio.c src/audio.h src/fdt.h src/log.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/console.o: src/console.c src/console.h src/font.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/memmap.o: src/memmap.c src/memmap.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/loader.o: src/loader.c src/loader.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/xnu_payload.o: src/xnu_payload.c src/xnu_payload.h src/loader.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/shim.elf: $(OUT)/start.o $(OUT)/vectors.o $(OUT)/handoff.o $(OUT)/main.o $(OUT)/console.o $(OUT)/memmap.o $(OUT)/loader.o $(OUT)/xnu_payload.o $(OUT)/dtbuild.o $(OUT)/fdt.o $(OUT)/gpu.o link.ld
	$(LD) --gc-sections -nostdlib -T link.ld -o $@ $(filter %.o,$^)
$(OUT)/Image: $(OUT)/shim.elf
	$(OBJCOPY) -O binary $< $@
$(OUT)/Image.gz: $(OUT)/Image
	gzip -9 -n -c $< > $@
$(OUT)/shim_b.img: $(OUT)/Image.gz $(OUT)/ramdisk.cpio
	python3 tools/mkboot.py $(OUT)/Image.gz $(OUT)/ramdisk.cpio $@
$(OUT)/shim_raw_b.img: $(OUT)/Image $(OUT)/ramdisk.cpio
	python3 tools/mkboot.py $(OUT)/Image $(OUT)/ramdisk.cpio $@
$(OUT):
	mkdir -p $(OUT)

hosttest:
	mkdir -p $(OUT)
	gcc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -o $(OUT)/memmaptest tests/host_memmap.c src/memmap.c
	$(OUT)/memmaptest fdt.dtb
	gcc -O1 -g -fsanitize=address,undefined -std=c11 -Wall -Wextra -Werror -Isrc -o $(OUT)/fdttest tests/host_fdt.c src/fdt.c
	$(OUT)/fdttest fdt.dtb
	gcc -O1 -g -fsanitize=address,undefined -std=c11 -Wall -Wextra -Werror -o $(OUT)/dtbuildtest tests/host_dtbuild.c src/dtbuild.c
	$(OUT)/dtbuildtest $(OUT)/dtbuild.adt
	python3 tests/test_dtbuild.py $(OUT)/dtbuild.adt

loadertest:
	$(MAKE) OUT=out-test XNU_PAYLOAD=0 out-test/ramdisk.cpio
	gcc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -o out-test/host_loader tests/host_loader.c src/loader.c
	out-test/host_loader out-test/ramdisk.cpio out-test/payload.bin
	python3 tests/test_ramdisk.py out-test/ramdisk.cpio out-test/payload.bin

xnutest:
	mkdir -p $(OUT)
	gcc -O1 -g -fsanitize=address,undefined -std=c11 -Wall -Wextra -Werror -o $(OUT)/host_xnu_payload tests/host_xnu_payload.c src/xnu_payload.c
	$(OUT)/host_xnu_payload
	python3 tests/test_xnu_packaging.py $(OUT)/xnu-fixture
	$(OUT)/host_xnu_payload $(OUT)/xnu-fixture/xnu_payload.bin
	$(OUT)/host_xnu_payload $(OUT)/xnu-fixture/xnu_payload_ramdisk.bin
	python3 tests/test_xnu_adt.py

sizes:
	@python3 -c 'import os; from pathlib import Path; d=Path("$(OUT)");\
files=["Image","Image.gz","ramdisk.cpio","shim_b.img","shim_raw_b.img"];\
[(print(f"{f:20} {os.path.getsize(d/f):>12,} bytes") if (d/f).exists() else None) for f in files]'

clean:
	@if [ -d "$(OUT)" ]; then find "$(OUT)" -mindepth 1 -maxdepth 1 -exec rm -rf -- {} +; fi
.PHONY: all clean hosttest loadertest xnutest sizes
