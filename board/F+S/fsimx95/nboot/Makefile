# SPDX-License-Identifier: GPL-2.0+
#
# Copyright 2025 F&S Elektronik Systeme GmbH
#
# Build NBoot image as a set of F&S images.
#
#  +---------------------+
#  | BOOT-INFO           | (Container)
#  +---------------------+
#  | BOARD-ID            |
#  +---------------------+
#  | BOARD-INFO          | (Container)
#  +---------------------+
#  | DRAM-TYPE (lpddr4x) | (Container)
#  +---------------------+
#  | DRAM-TYPE (lpddr5)  | (Container)
#  +---------------------+
#  | EXTRA               |
#  +---------------------+
#
# For the layout of a container image, see board/F+S/common/fus-common.mk.
# A detailed layout of the NBoot image is in board/F+S/common/fs_cntr_common.c.

include spl/include/autoconf.mk
include board/$(VENDOR)/common/fus-common.mk

# NBoot suffix with year and month. Please update for every release. If there
# needs to be more than one release within a month, add .1, .2, .3, ..., e.g.
# 2021.03.2 for the third release in March 2021.
NBOOT_SUFFIX = 2026.09.1

# Image type for mkimage
MKIMAGE_TYPE = imx8image

# - New BOARD-CFGs are added in board_info.cfg.
# - New DRAM-TIMINGs are added in lpddr4(x)_info.cfg)

# -----------------------------------------------------------------------------
#
# Rules for boot_info.fs.
#
# Data flow:
# 1. u-boot-spl.bin -> (cp) -> fsimx95_SPL.fsi
# 1. fsimx95_SPL.fsi -> (fsc) -> boot_info.fs

$(obj)/%_SM.fsi: $(srctree)/board/$(BOARDDIR)/m33_image.bin
	$(call cmd,copy)

$(obj)/%_SPL.fsi: spl/u-boot-spl.bin
	$(call cmd,copy)

$(obj)/%_CORTEX-M.fsi: $(srctree)/board/$(BOARDDIR)/m7_image.bin
	$(call cmd,copy)

$(eval $(call fsc,$(srctree),boot_info,-a 0x400-0x40 -t BOOT-INFO -d $(BOARD)))

# -----------------------------------------------------------------------------
#
# Rules for board_id.fsh.

$(obj)/board_id.fsh:
	${Q}cat /dev/null | $(FSIMG) -q -j -t BOARD-ID -d DUMMY-ID > $@

# -----------------------------------------------------------------------------
#
# Rules for board_info.fs.
#
# Data flow:
# 1. Dynamic macros + <cfg>.dts --> (cat) --> .<cfg>.dts.tmp
# 2. .<cfg>.dts.tmp + nboot-info.dtsi --> (dtc) --> <cfg>_BOARD-CFG.fsi
# 3. *_BOARD-CFG.fsi --> (fsc) --> board_info.fs

GIT_VERSION := $(shell KERNELVERSION=$(UBOOTVERSION) $(srctree)/scripts/setlocalversion $(srctree))
NBOOT_VERSION := ${NBOOT_SUFFIX}_${GIT_VERSION}

# 1. Prepend some macros with varying content to .dts file of each board cfg
quiet_cmd_cfg_dts_tmp = CAT     $@
      cmd_cfg_dts_tmp = \
	(echo "/* Macros with varying content */"; \
	echo "\#define NBOOT_VERSION \"$(NBOOT_VERSION)\""; \
	echo "\#define BOARD_CFG_NAME \"$(*F)\""; \
	echo "\#define SPL_SIZE $$(($$(stat -c %s $(obj)/boot_info.fs)))"; \
	cat $<) > $@

$(obj)/.%.dts.tmp: $(SRC_PATH)/%.dts $(obj)/boot_info.fs
	$(call cmd,cfg_dts_tmp)

# 2. Call device tree compiler (dtc) to build dtb files
$(obj)/%_BOARD-CFG.fsi: $(obj)/.%.dts.tmp
	$(call cmd,dtco)

# 3. Build F&S container image
$(eval $(call fsc,$(srctree),board_info,-a 0x400 -t BOARD-INFO -d $(BOARD)))

# -----------------------------------------------------------------------------
# Workarround for ELE Authentication Error
# ELE allows only 8 Images to be validated within a container.
# Pack 7 Images into one BOARD-INFO cntr
FS_GENCFG := $(srctree)/scripts/fs_gencfg.sh
NUM_IMG_PER_CNTR := 7
BCFG_NUM_CNTR := $(shell echo $$(( ($(words $(board_info_others)) + $(NUM_IMG_PER_CNTR) - 1) / $(NUM_IMG_PER_CNTR) )))
BOARD_CFG_CNTRS := \
	$(foreach n,$(shell seq 1 $$(( $(BCFG_NUM_CNTR)))), \
		$(obj)/board_info_$(n).fs)

$(shell $(FS_GENCFG) $(shell echo $$(( $(NUM_IMG_PER_CNTR) + 1 ))) $(srctree)/$(src)/board_info.cfg $(objtree)/$(src))

$(foreach bcfg, $(BOARD_CFG_CNTRS), \
	$(eval $(call fsc,$(objtree),$(notdir $(bcfg:.fs=)),-a 0x400 -t BOARD-INFO -d $(BOARD))))


# -----------------------------------------------------------------------------
#
# Rules for lpddr5_info.fs/lpddr4x_info.fs
#
# Data flow (<t> is either lpddr4 or lpddr4x):
# 1. dram-timings.lds --> (sed) --> .dram-timings.lds.tmp
# 2. <t>_imem_1d/dmem_1d/imem_2d/dmem_2d.bin --> .<t>_type-fw.bin.tmp
# 3. <t>_<timing>_timing.c --> (gcc) --> <t>_<timing>_timing.o
# 4. <t>_<timing>_timing.o -> (ld) -> .<t>_<timing>_timing.elf.tmp
# 5. .<t>_<timing>_timing.elf.tmp --> (objcopy) --> <t>_DRAM-TIMING.fsi
# 6. *_DRAM-TIMING.fsi --> (fsc) --> <t>_info.fs

define append_fw
	imem_size=`wc -c < $(1) | awk '{printf "%.8x", $$1}' | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/'`; \
	dmem_size=`wc -c < $(2) | awk '{printf "%.8x", $$1}' | sed 's/\(..\)\(..\)\(..\)\(..\)/\4\3\2\1/'`; \
	echo $$imem_size | xxd -r -p >> $@.unaligned; \
	echo $$dmem_size | xxd -r -p >> $@.unaligned; \
	cat $(1) $(2) >> $@.unaligned;
endef

LPDDR5_FW_FILES = \
	$(NXP_PATH)/lpddr5_imem_v202409.bin \
	$(NXP_PATH)/lpddr5_dmem_v202409.bin \
	$(NXP_PATH)/lpddr5_imem_qb_v202409.bin \
	$(NXP_PATH)/lpddr5_dmem_qb_v202409.bin
LPDDR5_CFG = $(srctree)/$(src)/lpddr5_info.cfg

$(obj)/lpddr5_DRAM-FW.fsi: $(LPDDR5_FW_FILES)

LPDDR4X_FW_FILES = \
	$(NXP_PATH)/lpddr4x_imem_v202409.bin \
	$(NXP_PATH)/lpddr4x_dmem_v202409.bin \
	$(NXP_PATH)/lpddr4x_imem_qb_v202409.bin \
	$(NXP_PATH)/lpddr4x_dmem_qb_v202409.bin
LPDDR4X_CFG = $(srctree)/$(src)/lpddr4x_info.cfg

$(obj)/lpddr4x_DRAM-FW.fsi: $(LPDDR4X_FW_FILES)

# 1. Build final linker script by replacing ###DRAM_TIMING_ADDR### with value
DRAM_TIMING_ADDR = ${CONFIG_SAVED_DRAM_TIMING_BASE}
DRAM_TIMINGS_LDS = $(obj)/.dram-timings.lds.tmp
DRAM_TIMINGS_REPLACE_SED_CMD = \
	-e "s/\#\#\#DRAM_TIMING_ADDR\#\#\#/$(DRAM_TIMING_ADDR)/g"

$(DRAM_TIMINGS_LDS): $(SRC_PATH)/dram-timings.lds
	$(call cmd,sed,$(DRAM_TIMINGS_REPLACE_SED_CMD))

# 2. Prepare DRAM firmware by padding and concatenating single firmware files
quiet_cmd_ddrfw = DDRFW   $@
cmd_ddrfw = \
	: > $@.unaligned; \
	$(call append_fw,$(word 1,$^),$(word 2,$^)) \
	$(call append_fw,$(word 3,$^),$(word 4,$^)) \
	dd if=$@.unaligned of=$@ bs=8 conv=sync; \
	rm -f $@.unaligned

$(obj)/%_DRAM-FW.fsi:
	$(call cmd,ddrfw)

# 3. Prepare DRAM-QB region
$(obj)/%_DRAM-QB.fsi:
	${Q}dd if=/dev/zero of=$@ bs=1024 count=64

# 4. Compile DRAM timings
$(obj)/%_timing.o: TYPE = $(*F).x
$(obj)/%_timing.o: $(SRC_PATH)/%_timing.c
	$(call cmd,dram_cc)

# 5. Link DRAM timings with our own linker skript
$(obj)/.%_timing.elf.tmp: $(obj)/%_timing.o $(DRAM_TIMINGS_LDS)
	$(call cmd,dram_elf,$(DRAM_TIMINGS_LDS))

# 6. Convert timings from ELF to binary format
$(obj)/%_DRAM-TIMING.fsi: $(obj)/.%_timing.elf.tmp
	$(call cmd,dram_bin)

# 7. Create lpddr5_info.fs/lpddr4x_info.fs
ifneq ($(wildcard $(LPDDR5_CFG)),)
$(eval $(call fsc,$(srctree),lpddr5_info,-a 0x400 -t DRAM-INFO -d lpddr4))
endif

ifneq ($(wildcard $(LPDDR4X_CFG)),)
$(eval $(call fsc,$(srctree),lpddr4x_info,-a 0x400 -t DRAM-INFO -d lpddr4x))
endif

# -----------------------------------------------------------------------------
# Workarround for ELE Authentication Error
# ELE allows only 8 Images to be validated within a container.
# Pack 7 Images into one DRAM-INFO cntr

ifneq ($(wildcard $(LPDDR5_CFG)),)
LPDDR5_NUM_CNTR := $(shell echo $$(( ($(words $(lpddr5_info_others)) + $(NUM_IMG_PER_CNTR) - 1) / $(NUM_IMG_PER_CNTR) )))
LPDDR5_CNTRS := \
	$(foreach n,$(shell seq 1 $$(( $(LPDDR5_NUM_CNTR)))), \
		$(obj)/lpddr5_info_$(n).fs)

$(shell $(FS_GENCFG) $(shell echo $$(( $(NUM_IMG_PER_CNTR) + 1 ))) $(srctree)/$(src)/lpddr5_info.cfg $(objtree)/$(src))

$(foreach lpddr5, $(LPDDR5_CNTRS), \
	$(eval $(call fsc,$(objtree),$(notdir $(lpddr5:.fs=)),-a 0x400 -t DRAM-INFO -d lpddr5)))
endif

ifneq ($(wildcard $(LPDDR4X_CFG)),)
LPDDR4X_NUM_CNTR := $(shell echo $$(( ($(words $(lpddr4x_info_others)) + $(NUM_IMG_PER_CNTR) - 1) / $(NUM_IMG_PER_CNTR) )))
LPDDR4X_CNTRS := \
	$(foreach n,$(shell seq 1 $$(( $(LPDDR4X_NUM_CNTR)))), \
		$(obj)/lpddr4x_info_$(n).fs)

$(shell $(FS_GENCFG) $(shell echo $$(( $(NUM_IMG_PER_CNTR) + 1 ))) $(srctree)/$(src)/lpddr4x_info.cfg $(objtree)/$(src))

$(foreach lpddr4x, $(LPDDR4X_CNTRS), \
	$(eval $(call fsc,$(objtree),$(notdir $(lpddr4x:.fs=)),-a 0x400 -t DRAM-INFO -d lpddr4x)))
endif

# -----------------------------------------------------------------------------
#
# Rules for extra.fs. This is not a container image, just a simple F&S image.
#
# Data flow:
# 1. <script>.sh --> addfsheader --> .<script>.sh.fs.tmp
# 2. .<script>.sh.fs.tmp --> addfsheader --> extra.fs

EXTRA_FILES = addfsheader.sh fsimage.sh
EXTRA_FILES_OBJ = $(addprefix $(obj)/,$(addsuffix .fs,$(EXTRA_FILES)))

$(obj)/%.sh.fs: $(srctree)/scripts/%.sh
	$(call cmd,fsimg, -t BASH-SCRIPT -d $(*F) $<)

$(obj)/extra.fs: $(EXTRA_FILES_OBJ)
	$(call cmd,fsimg, -t EXTRA -a 0x400-0x40 -d $(BOARD) $^)

# -----------------------------------------------------------------------------
#
# Rules for nboot.fs. This consists of a group of F&S images.
#
# Data flow:
# 1. $(NBOOT_FILES) --> (cat) --> nboot-<arch>-<vers>.fs
# 2. nboot-<arch>-<vers>.fs --> (cp) --> nboot.fs

NBOOT_FILES = \
	$(obj)/boot_info.fs \
	$(obj)/board_id.fsh \
	$(BOARD_CFG_CNTRS) \
	$(if $(wildcard $(LPDDR5_CFG)),$(LPDDR5_CNTRS)) \
	$(if $(wildcard $(LPDDR4X_CFG)),$(LPDDR4X_CNTRS)) \
	$(obj)/extra.fs

nboot-$(BOARD)-$(NBOOT_SUFFIX).fs: $(NBOOT_FILES)
	$(call cmd,cat)

nboot.fs: nboot-$(BOARD)-$(NBOOT_SUFFIX).fs
	$(call cmd,copy)

PHONY += nboot
nboot: nboot.fs
	@echo "Finished doing nboot"
