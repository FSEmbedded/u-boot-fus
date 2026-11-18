# SPDX-License-Identifier:	GPL-2.0+
#
# Self-extracting compressed U-Boot (uboot.sfx), shared by the board
# Makefiles of the i.MX6 and Vybrid boards. The top Makefile builds it
# with "$(build)=board/$(BOARDDIR) uboot.sfx".

# Object paths are relative to $(obj), as kbuild expects for targets. Only
# then does kbuild create the output directories (O= builds) and read back
# the saved command lines.
sfx-common := ../common

uboot-sfx-y := $(sfx-common)/sfx_armv7.o $(sfx-common)/sfx_uboot.o
uboot-sfx-$(CONFIG_FS_SFX_UBOOT_LZMA) += $(sfx-common)/unlzma_uboot.o

ifeq ($(CONFIG_FS_SFX_UBOOT_ZSTD),y)
uboot-sfx-y += \
	$(sfx-common)/unzstd_uboot.o \
	$(sfx-common)/zstd/decompress/zstd_decompress.o \
	$(sfx-common)/zstd/decompress/zstd_decompress_block.o \
	$(sfx-common)/zstd/decompress/huf_decompress.o \
	$(sfx-common)/zstd/decompress/zstd_ddict.o \
	$(sfx-common)/zstd/common/zstd_common.o \
	$(sfx-common)/zstd/common/entropy_common.o \
	$(sfx-common)/zstd/common/fse_decompress.o \
	$(sfx-common)/zstd/common/error_private.o \
	$(sfx-common)/zstd/xxhash.o

# Built by arch/arm/lib
uboot-sfx-lib-y := memset.o memcpy.o lib1funcs.o
uboot-sfx-lib-$(CONFIG_USE_ARCH_MEMMOVE) += memmove.o
endif

targets += $(uboot-sfx-y)

# sfx_armv7.S pulls the images in with .incbin, which the dependency file
# does not record.
sfx-incbin-y := u-boot.bin
sfx-incbin-$(CONFIG_FS_SFX_UBOOT_ZSTD) += u-boot.bin.zst
sfx-incbin-$(CONFIG_FS_SFX_UBOOT_LZMA) += u-boot.bin.lzma
$(obj)/$(sfx-common)/sfx_armv7.o: $(addprefix $(objtree)/,$(sfx-incbin-y))

LDFLAGS_.uboot.sfx.tmp = -T $(srctree)/$(src)/sfx_uboot.lds
.uboot.sfx.tmp: $(addprefix $(obj)/,$(uboot-sfx-y)) \
		$(addprefix $(objtree)/arch/arm/lib/,$(uboot-sfx-lib-y))
	$(call if_changed,ld)

OBJCOPYFLAGS_uboot.sfx = -j .uboot_sfx -j .ubootcomp -O binary
uboot.sfx: .uboot.sfx.tmp
	$(call if_changed,objcopy)
