// SPDX-License-Identifier: GPL-2.0+
/*
 * fat_fus_write.c
 *
 * Write support for the F&S FAT driver: builds the write code of the
 * original FAT driver under private names and mounts it on the device and
 * partition of the current F&S mount. Reading, listing and wildcards stay
 * with fat_fus.c.
 */

/* Original layout of dir_entry and fsdata in fat.h */
#undef CONFIG_FAT_FUS

/* Global names that fat_fus.c or the wrappers below define */
#define fat_set_blk_dev		orig_fat_set_blk_dev
#define fat_register_device	orig_fat_register_device
#define file_fat_detectfs	orig_file_fat_detectfs
#define fat_exists		orig_fat_exists
#define fat_size		orig_fat_size
#define fat_read_file		orig_fat_read_file
#define file_fat_read		orig_file_fat_read
#define fat_close		orig_fat_close
#define file_fat_write		orig_file_fat_write
#define fat_unlink		orig_fat_unlink
#define fat_mkdir		orig_fat_mkdir

#include "fat_write.c"

#undef file_fat_write
#undef fat_unlink
#undef fat_mkdir

/* Mount the original driver on the current F&S mount */
static int fat_fus_write_mount(void)
{
	struct disk_partition *info;
	struct blk_desc *dev = fat_fus_get_dev(&info);

	if (!dev || orig_fat_set_blk_dev(dev, info)) {
		printf("Error: FAT write cannot mount this file system\n");
		return -1;
	}

	return 0;
}

int file_fat_write(const char *filename, void *buffer, loff_t offset,
		   loff_t maxsize, loff_t *actwrite)
{
	if (fat_fus_write_mount())
		return -1;

	return orig_file_fat_write(filename, buffer, offset, maxsize, actwrite);
}

int fat_unlink(const char *filename)
{
	if (fat_fus_write_mount())
		return -1;

	return orig_fat_unlink(filename);
}

int fat_mkdir(const char *dirname)
{
	if (fat_fus_write_mount())
		return -1;

	return orig_fat_mkdir(dirname);
}
