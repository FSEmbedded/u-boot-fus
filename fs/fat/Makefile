# SPDX-License-Identifier: GPL-2.0+
#

obj-$(CONFIG_$(SPL_)FAT_ORIG) = fat.o
ifdef CONFIG_FAT_FUS
obj-$(CONFIG_$(SPL_)FAT_WRITE) += fat_fus_write.o
else
obj-$(CONFIG_$(SPL_)FAT_WRITE) = fat_write.o
endif
obj-$(CONFIG_FAT_FUS) += fat_fus.o
