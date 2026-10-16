/*
 * fat.c
 *
 * (C) 2012-2018 Hartmut Keller (keller@fs-net.de)
 *
 * SPDX-License-Identifier:	GPL-2.0+
 */

#include <common.h>
#include <blk.h>
#include <config.h>
#include <fat.h>			/* struct fsdata, ATTR*, ... */
#include <fat_fus.h>			/* struct filesystem, ... */
#include <wildcard.h>
#include <asm/byteorder.h>
#include <asm/unaligned.h>
#include <part.h>
#include <malloc.h>
#include <linux/compiler.h>		/* __aligned() */
#include <memalign.h>			/* ALLOC_CACHE_ALIGN_BUFFER */
#include <linux/err.h>			/* IS_ERR() */
#include <div64.h>
#include <linux/log2.h>

#define CONFIG_SUPPORT_VFAT

/* Maximum Long File Name length supported here is 128 UTF-16 code units */
#define VFAT_SEQ_MAX	19	    /* Maximum slots, each 13 UTF-16 chars */
#define FAT_DEF_VOLUME	"NO NAME"   /* Default volume name if not found */

#define INVALID_CLUSTER	0xFFFFFFFF

/* Directory preload size, must be a multiple of the sector size 512 (0x200) */
#ifndef CONFIG_SYS_FAT_PRELOAD_DIR
#define CONFIG_SYS_FAT_PRELOAD_DIR 4096
#endif

/* FAT preload size, must be a multiple of 3 and the sector size 512 (0x200) */
#ifndef CONFIG_SYS_FAT_PRELOAD_FAT
#define CONFIG_SYS_FAT_PRELOAD_FAT 3072
#endif

/* A FAT chunk has at least 3 sectors (one FAT12 entry pattern) */
#define FAT_BUFFER_SIZE	(CONFIG_SYS_FAT_PRELOAD_FAT > 3 * 4096 ? \
			 CONFIG_SYS_FAT_PRELOAD_FAT : 3 * 4096)

#define DOS_BOOT_MAGIC_OFFSET	0x1fe

#define TO_FAT_DIRINFO(wdi)	((struct fat_dirinfo *)wdi)
#define TO_WC_DIRINFO(fdi)	((struct wc_dirinfo *)fdi)
#define IS_FAT_CHAR(c)		((c >= 32) && (c <= 255) && (c != 127))

/* Directory entry; the generic wc_dirinfo must be part of it; these entries
   are allocated with fat_alloc_dir() and released with fat_free_dir() */
struct fat_dirinfo {
	/* Info seen from outside */
	struct wc_dirinfo wdi;

	/* Internal info/state to load directory in chunks and access data */
	__u32 dir_cluster;		/* Current dir cluster, 0: root dir */
	__u32 cluster_offset;		/* Offset within cluster or fix dir */
	__u32 cluster_index;		/* Position of dir_cluster in chain */
	__u32 preload_offset;		/* Dir entry offset in preload data */
	__u32 preload_count;		/* Number of preloaded sectors */
};

static struct blk_desc *cur_dev;
static unsigned int cur_part_nr;
static struct disk_partition cur_part_info;

/* Device specific data; if we allow parallel access to more than one FAT
   device in the future, we must allocate this dynamically. The following
   dir_buffer and fat_buffer are also part of the device data */
static struct fsdata myfsdata;

/* Buffer to cache directory entries */
__u8 dir_buffer[CONFIG_SYS_FAT_PRELOAD_DIR] __aligned(ARCH_DMA_MINALIGN);

/* Buffer to cache FAT table entries */
__u8 fat_buffer[FAT_BUFFER_SIZE] __aligned(ARCH_DMA_MINALIGN);


#ifdef CONFIG_SUPPORT_VFAT
/* Indexes into a VFAT longname slot where there are UTF16 characters; this
   array is also required by FAT writing functions */
const int slot_index_table[13] = {
	1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
};

/*
 * Calculate checksum of a short.
 *
 * Parameter:
 *   dirname: Pointer to name from directory entry (8+3 = 11 characters)
 *
 * Return:
 *   Checksum
 */
__u8 fat_checksum(const char *dirname)
{
	__u8 cs = 0;
	int i;

	for (i = 0; i < 11; i++)
		cs = (((cs & 1) << 7) | (cs >> 1)) + dirname[i];

	return cs;
}
#endif

int fat_register_device(struct blk_desc *dev_desc, int part_no)
{
	struct disk_partition info;

	/* First close any currently found FAT filesystem */
	cur_dev = NULL;

	/* Read the partition table, if present */
	if (part_get_info(dev_desc, part_no, &info)) {
		if (part_no != 0) {
			printf("** Partition %d not valid on device %d **\n",
					part_no, dev_desc->devnum);
			return -1;
		}

		info.start = 0;
		info.size = dev_desc->lba;
		info.blksz = dev_desc->blksz;
		info.name[0] = 0;
		info.type[0] = 0;
		info.bootable = 0;
#if CONFIG_IS_ENABLED(PARTITION_UUIDS)
		info.uuid[0] = 0;
#endif
	}

	return fat_set_blk_dev(dev_desc, &info);
}

/**
 * disk_read() - Load consecutive blocks from block device.
 * @sector: Sector where to start loading
 * @count:  Number of sectors to load
 * @buffer: Buffer where to store the loaded data
 *
 * Return:
 * Number of read sectors; if smaller than count, this indicates an error
 */
static __u32 disk_read(__u32 sector, __u32 count, void *buffer)
{
	__u32 ret;

	debug("Reading %u sectors from sector 0x%x\n", count, sector);
	if (!cur_dev)
		return 0;

	sector += cur_part_info.start;

	ret = blk_dread(cur_dev, sector, count, buffer);
	if (ret != count)
		ret = -1;

	return ret;
}

static __u32 clust2sect(struct fsdata *mydata, __u32 cluster)
{
	return mydata->data_sect + (cluster - 2) * mydata->clust_size;
}

/**
 * get_shortname() - Get a short filename from a 8+3 directory entry
 * @name:    Pointer to buffer where to store name; the size of the buffer is
 *           WC_NAME_MAX characters which is always sufficient for short names
 * @dirname: Pointer to name from directory entry (8+3 = 11 characters)
 * @lcase:   Flags whether basename and extension are upper or lower case
 *
 * A FAT short name may not contain leading blanks, as any blank in the first
 * positon of the basename or extension is interpreted as an empty basename or
 * extension respectively. Trailing blanks in the basename and/or the
 * extension are padding and are removed. Other blanks are allowed!
 *
 * The basename is always stored in upper case, but it can be either fully
 * lower case or fully upper case, depending on a bit in the lcase entry. The
 * same is true for the extension. So abc.def, ABC.def, abc.DEF and ABC.DEF
 * are valid combinations for short names, but Abc.def must be saved as a long
 * name.
 */
static void get_shortname(char *name, const char *dirname, __u8 lcase)
{
	int src = 0;
	int dst = 0;
	char c = dirname[src];

	if (c != ' ') {
		/* Copy basename */
		if (c == aRING)
			c = DELETED_FLAG;
		do {
			if (lcase & (1 << 3))
				TOLOWER(c);
			name[dst++] = c;
			c = dirname[++src];
		} while (src < 8);

		/* Remove trailing blanks (padding); we don't need to check
		   dst for zero as we know that the basename contains at least
		   one non-blank character */
		while (name[dst-1] == ' ')
			dst--;
	} else {
		/* Skip to extension */
		src = 8;
		c = dirname[src];
	}

	if (c != ' ') {
		/* Insert '.' and copy extension */
		name[dst++] = '.';
		do {
			if (lcase & (1 << 4))
				TOLOWER(c);
			name[dst++] = c;
			if (src >= 10)
				break;
			c = dirname[++src];
		} while (c && (c != ' '));

		/* Remove trailing blanks (padding); we don't need to check
		   dst for zero as the extension contains at least one
		   non-blank character (and of course '.' is also present) */
		while (name[dst-1] == ' ')
			dst--;
	}
	name[dst] = '\0';
}

/**
 * get_fatent() - Get the FAT table entry at given index
 * @mydata:  Pointer to device specific information
 * @cluster: Index into FAT table from where to get next value
 *
 * Get the FAT table entry at given index, i.e. return the next cluster in the
 * file; the FAT table may have 12, 16 or 32 bit entries.
 *
 * Return:
 * Next cluster, or 0 on failure
 */
static __u32 get_fatent(struct fsdata *mydata, __u32 cluster)
{
	__u32 bufnum;
	__u32 offset;
	__u8 *fatentry;
	__u32 ret = 0;

	if ((cluster < 2) || (cluster >= mydata->max_cluster))
		return ret;

	bufnum = cluster / mydata->fatbuf_entries;
	offset = cluster - bufnum * mydata->fatbuf_entries;

	/* Load according chunk of FAT to the cache (if not already loaded) */
	if (bufnum != mydata->fatbufnum) {
		__u32 count = mydata->fatbuf_sectors;
		__u32 sector = bufnum * count;

		/* The boot sector may declare a FAT shorter than the clusters */
		if (sector >= mydata->fat_length)
			return ret;
		if (sector + count > mydata->fat_length)
			count = mydata->fat_length - sector;
		sector += mydata->fat_sect;

		debug("Read FAT bufnum: %d, sector: %u, count: %u\n",
		      bufnum, sector, count);
		/* A failed read may leave the cache partly overwritten */
		mydata->fatbufnum = (__u32)-1;
		if (disk_read(sector, count, mydata->fatbuf) != count)
			return ret;

		mydata->fatbufnum = bufnum;
	}

	/* Get the actual entry from the table */
	fatentry = mydata->fatbuf;
	switch (mydata->fatsize) {
	case 32:
		/* The upper 4 bits are reserved */
		ret = get_unaligned_le32(fatentry + offset * 4) & 0x0FFFFFFF;
		break;
	case 16:
		fatentry += offset * 2;
		ret = (fatentry[1] << 8) | fatentry[0];
		break;
	case 12:
		fatentry += offset/2*3;
		ret = (fatentry[2] << 16) | (fatentry[1] << 8) | fatentry[0];
		if (offset & 1)
			ret >>= 12;
		else
			ret &= 0xfff;
		break;
	}
	debug("FAT%u: ret: %08x, offset: %04x\n",
	      mydata->fatsize, ret, offset);

	return ret;
}


/**
 * fat_dir_preload() - Load the next chunk of the directory
 * @mydata: Pointer to device specific information
 * @fdi:    Pointer to directory path
 *
 * Load the next chunk of the directory into the directory preload buffer.
 *
 * Return:
 *  1 - OK, next chunk is loaded;
 *  0 - Done, end of directory, no more chunks;
 * -1 - Error while reading data from device
 */
static int fat_dir_preload(struct fsdata *mydata, struct fat_dirinfo *fdi)
{
	__u32 count;
	__u32 sector;

	if (!fdi->dir_cluster && !mydata->rootdir_length)
		fdi->dir_cluster = mydata->rootdir_clust;

	if (fdi->dir_cluster) {
		/* Read from (root or sub-) directory located in data region */
		count = mydata->clust_size - fdi->cluster_offset;
		if (!count) {
			__u32 cluster;

			/* Get next cluster */
			cluster = get_fatent(mydata, fdi->dir_cluster);
			if (cluster >= mydata->eof)
				return 0;
			/* A directory has at most 65536 entries (2 MiB); this
			   also ends a cluster chain that loops */
			if (++fdi->cluster_index * mydata->clust_size
			    * mydata->sect_size >= 2 * 1024 * 1024)
				return -1;
			fdi->dir_cluster = cluster;
			fdi->cluster_offset = 0;
			count = mydata->clust_size;
		}
		/* From a dir entry, the boot sector or the FAT */
		if ((fdi->dir_cluster < 2)
		    || (fdi->dir_cluster >= mydata->max_cluster))
			return -1;
		sector = clust2sect(mydata, fdi->dir_cluster);
	} else {
		/* Read from fixed size root directory */
		count = mydata->rootdir_length - fdi->cluster_offset;
		if (!count)
			return 0;
		sector = mydata->rootdir_sect;
	}
	sector += fdi->cluster_offset;
	if (count * mydata->sect_size > CONFIG_SYS_FAT_PRELOAD_DIR)
		count = CONFIG_SYS_FAT_PRELOAD_DIR / mydata->sect_size;
	fdi->preload_count = count;
	if (disk_read(sector, count, mydata->dirbuf) != count)
		return -1;

	return 1;
}

/**
 * fat_alloc_dir() - Allocate a directory entry
 *
 * Allocate a directory entry; we allocate a fat_dirinfo, but we return a
 * pointer to the embedded wc_dirinfo. All functions that are called from the
 * wildcard module also pass this pointer, so we always have to convert it
 * back to the surrounding fat_dirinfo.
 *
 * Return:
 * Pointer to the embedded wc_dirinfo, NULL on error
 */
static struct wc_dirinfo *fat_alloc_dir(void)
{
	struct fat_dirinfo *fdi;

	fdi = malloc(sizeof(struct fat_dirinfo));
	if (!fdi)
		return NULL;

	return TO_WC_DIRINFO(fdi);
}

/**
 * fat_free_dir() - Free a directory entry
 * @wdi: Pointer to directory entry
 */
static void fat_free_dir(struct wc_dirinfo *wdi)
{
	free(TO_FAT_DIRINFO(wdi));
}

/**
 * fat_get_fileinfo() - Get next directory entry
 * @wdi: Pointer to directory entry (data will be updated)
 * @wfi: Pointer to structure where to store file information
 *
 * Get next directory entry and return the type, size and name of the file.
 *
 * Return:
 *  1 - OK, found another entry;
 *  0 - Done, no more entries;
 * -1 - Error while reading data from device
 */
static int fat_get_fileinfo(struct wc_dirinfo *wdi, struct wc_fileinfo *wfi)
{
	int ret;
	struct dir_entry *dentry;
	struct fat_dirinfo *fdi = TO_FAT_DIRINFO(wdi);
	struct fsdata *mydata = &myfsdata;
#ifdef CONFIG_SUPPORT_VFAT
	struct dir_slot *dslot;		/* Directory entry as VFAT name slot */
	__u8 *ds;			/* Directory entry as byte array */
	char *namepart;
	int i;
	int n;
	unsigned int c;
	__u8 alias_checksum = 0;
	__u8 id;
#endif

	wfi->file_name[0] = '\0';
	wfi->file_name[WC_NAME_MAX - 1] = '\0';
	if (fdi->wdi.flags & WC_FLAGS_REWIND) {
		fdi->wdi.flags &= ~WC_FLAGS_REWIND;
		fdi->preload_offset = 0;
		fdi->cluster_index = 0;

		/* If we the beginning of the directory is not in the preload
		   buffer anymore, we have to reload it */
		if ((fdi->dir_cluster != fdi->wdi.reference)
		    || (fdi->cluster_offset != 0)) {
			fdi->dir_cluster = fdi->wdi.reference;
			fdi->cluster_offset = 0;
			fdi->preload_count = 0;
		}
	}
	if (fdi->wdi.flags & WC_FLAGS_RELOAD) {
		fdi->wdi.flags &= ~WC_FLAGS_RELOAD;
		fdi->preload_count = 0;
	}

	for (;;) {
		if (!fdi->preload_count) {
			ret = fat_dir_preload(mydata, fdi);
			if (ret <= 0)
				return ret; /* Error or done */
		}

		dentry = (struct dir_entry *)
			               (mydata->dirbuf + fdi->preload_offset);
		if (dentry->name[0] == 0)
			return 0;	/* First unused entry: done */

		fdi->preload_offset += sizeof(struct dir_entry);
		if (fdi->preload_offset
		    >= fdi->preload_count * mydata->sect_size) {
			fdi->preload_offset = 0;
			fdi->cluster_offset += fdi->preload_count;
			fdi->preload_count = 0;
		}

		if (dentry->name[0] == DELETED_FLAG)
			continue;

#ifdef CONFIG_SUPPORT_VFAT
		if ((dentry->attr & ATTR_VFAT) == ATTR_VFAT) {
			/* Get VFAT longname slot */
			dslot = (struct dir_slot *)dentry;
			id = dslot->id;
			if (id & DELETED_LONG_ENTRY) {
				printf("### DELETED_LONG_ENTRY\n");
				continue;
			}
			if (id & LAST_LONG_ENTRY_MASK) {
				/* New filename, clear old content */
				alias_checksum = dslot->alias_checksum;
				id &= ~LAST_LONG_ENTRY_MASK;
				memset(wfi->file_name, 0, WC_NAME_MAX);
			}
			if (--id > VFAT_SEQ_MAX) {
				printf("### Bad VFAT slot index\n");
				continue;
			}

			ds = (__u8 *)dslot;
			namepart = &wfi->file_name[id*13];

			/* The last slot has room for 8 chars only, keep the NUL */
			n = min(13, WC_NAME_MAX - 1 - id * 13);
			i = 0;
			do {
				int idx = slot_index_table[i];

				c = ds[idx + 1] * 256 + ds[idx];
				if (c && !IS_FAT_CHAR(c))
					c = '_';
				namepart[i] = (char)c;
			} while (c && (++i < n));
			continue;
		}

		/* Do we have a long name and does the checksum match? Then
		   this directory entry is the short name alias for the VFAT
		   long name entry, use the long name */
		if (wfi->file_name[0]
		    && (fat_checksum(dentry->name) == alias_checksum)) {
			break;
		}
#endif
		get_shortname(wfi->file_name, dentry->name, dentry->lcase);
		break;
	}

	/* Fill in fileinfo data */
	if (dentry->attr & ATTR_DIR)
		wfi->file_type = WC_TYPE_DIRECTORY;
	else if (dentry->attr & ATTR_VOLUME)
		wfi->file_type = WC_TYPE_VOLUME;
	else
		wfi->file_type = WC_TYPE_REGULAR;
	wfi->file_size = (loff_t)FAT2CPU32(dentry->size);
	wfi->reference = FAT2CPU16(dentry->start);
	if (mydata->fatsize == 32)
		wfi->reference += FAT2CPU16(dentry->starthi) << 16;

	return 1;
}

/**
 * fat_read_at() - Read the file
 * @wdi:     Pointer to current directory entry
 * @wfi:     Information of file to load; wfi->reference is start cluster
 * @buffer:  Pointer to buffer where to store data
 * @skip:    Number of bytes to skip at beginning of file
 * @len:     Maximum number of bytes to read (0: whole/remaining file)
 * @actread: Number of actually read bytes
 *
 * Read the file given in wfistarting at cluster wfi->reference.
 *
 * ATTENTION: We are re-using the directory preload buffer here. This should
 * be no problem as long as we don't require the directory content anymore.
 *
 * Return:
 * Error code (<0) or 0 for success.
 */
static int fat_read_at(struct wc_dirinfo *wdi, struct wc_fileinfo *wfi,
		       void *buffer, loff_t skip, loff_t len, loff_t *actread)
{
	unsigned long bytes_next_chunk;
	unsigned long total_bytes_loaded = 0;
	unsigned long remaining;
	struct fsdata *mydata = &myfsdata;
	unsigned long bytes_per_cluster;
	unsigned long sect_size;
	int warning = 0;
	__u32 cluster;
	__u32 tmp;
	__u32 sector_count;
	__u32 sector;

	remaining = (unsigned long)wfi->file_size;
	if (!remaining || (skip >= remaining))
		goto out;		/* Empty file or seek past EOF */
	if (len && (remaining > skip + len))
		remaining = skip + len;
	if (!buffer) {
		total_bytes_loaded = remaining;
		goto out;		/* Do not read, just return count */
	}

	sect_size = mydata->sect_size;
	bytes_per_cluster = mydata->clust_size * sect_size;
	cluster = wfi->reference;
	if ((cluster < 2) || (cluster >= mydata->max_cluster))
		return -EIO;

	/* A file cannot be larger than the data region, so a looping cluster
	   chain reads no more than a valid file could */
	if (wfi->file_size
	    > (__u64)(mydata->max_cluster - 2) * bytes_per_cluster)
		return -EIO;

	do {
		/* Combine sectors to a long chunk if they are in sequence */
		sector = clust2sect(mydata, cluster);
		bytes_next_chunk = 0;
		do {
			if (remaining <= bytes_per_cluster) {
				bytes_next_chunk += remaining;
				remaining = 0;
				break;
			}
			bytes_next_chunk += bytes_per_cluster;
			remaining -= bytes_per_cluster;

			tmp = cluster;
			cluster = get_fatent(mydata, cluster);

			/* Return on unexpected EOF or invalid cluster */
			if ((cluster < 2) || (cluster >= mydata->max_cluster))
				return -EIO;
		} while (cluster == tmp + 1);

		debug("Next chunk: 0x%lx bytes at sector 0x%x\n",
		      bytes_next_chunk, sector);

		/* Number of full sectors in this chunk */
		sector_count = bytes_next_chunk / sect_size;

		/* Skip unwanted full sectors at beginning of chunk */
		if (skip) {
			__u32 sectors_to_skip;
			unsigned long bytes_to_skip;
			unsigned long long temp = (unsigned long long)skip;

			do_div(temp, sect_size);
			sectors_to_skip = (__u32)temp;
			if (sectors_to_skip > sector_count)
				sectors_to_skip = sector_count;
			sector_count -= sectors_to_skip;
			bytes_to_skip = sectors_to_skip * sect_size;
			bytes_next_chunk -= bytes_to_skip;
			skip -= bytes_to_skip;
			debug("Skip 0x%lx bytes (=%u full sectors) at sector "
			      "0x%x\n", bytes_to_skip, sectors_to_skip, sector);
			sector += sectors_to_skip;
		}
		
		/* Skip part of a sector and read part of a sector if the
		   beginning is not at a sector boundary. */
		if (skip && bytes_next_chunk) {
			unsigned long bytes_to_copy;
			bytes_to_copy = sect_size;
			if (bytes_to_copy > bytes_next_chunk)
				bytes_to_copy = bytes_next_chunk;
			bytes_next_chunk -= bytes_to_copy;
			bytes_to_copy -= skip;
			debug("Skip 0x%llx bytes and read 0x%lx bytes at"
			      " sector 0x%x\n", skip, bytes_to_copy, sector);
			if (disk_read(sector, 1, mydata->dirbuf) != 1)
				return -EIO;
			memcpy(buffer, mydata->dirbuf + skip, bytes_to_copy);
			total_bytes_loaded += bytes_to_copy;
			buffer += bytes_to_copy;
			skip = 0;
			sector++;
			if (sector_count > 0)
				sector_count--;
		}

		/* Load full sectors */
		if (sector_count) {
			debug("Load 0x%lx bytes (=%d full sectors) at sector "
			      "0x%x\n", sector_count * sect_size, sector_count,
			      sector);
			if ((unsigned long)buffer & (ARCH_DMA_MINALIGN - 1)) {
				void *temp = mydata->dirbuf;
				__u32 i;

				/* Read sectors with single reads */
				if (!warning) {
					puts("Buffer unaligned, using slow"
					     " single-sector reads\n");
					warning = 1;
				}
				for (i = 0; i < sector_count; i++) {
					if (disk_read(sector, 1, temp) != 1)
						return -EIO;
					sector++;
					memcpy(buffer, temp, sect_size);
					buffer += sect_size;
					total_bytes_loaded += sect_size;
					bytes_next_chunk -= sect_size;
				}
			} else {
				unsigned long bytes_loaded;

				/* Read sectors in one go */
				if (disk_read(sector, sector_count, buffer)
				    != sector_count)
					return -EIO;
				sector += sector_count;
				bytes_loaded = sector_count * sect_size;
				buffer += bytes_loaded;
				bytes_next_chunk -= bytes_loaded;
				total_bytes_loaded += bytes_loaded;
			}
		}

		/* Load final bytes from last sector. */
		if (bytes_next_chunk) {
			debug("Load 0x%lx bytes and ignore 0x%lx bytes"
			      " from sector 0x%x\n", bytes_next_chunk,
			      sect_size - bytes_next_chunk, sector);
			if (disk_read(sector, 1, mydata->dirbuf) != 1)
				return -EIO;
			memcpy(buffer, mydata->dirbuf, bytes_next_chunk);
			total_bytes_loaded += bytes_next_chunk;
			buffer += bytes_next_chunk;
			bytes_next_chunk = 0;
		}
	} while (remaining);

out:
	if (actread)
		*actread = total_bytes_loaded;

	return 0;
}

/* Callback functions for wildcard module to access directories and files */
const struct wc_fsops fat_ops = {
	"FAT",
	fat_alloc_dir,
	fat_free_dir,
	fat_get_fileinfo,
	fat_read_at,
	NULL,
	NULL
};

/**
 * file_fat_ls() - List directory contents
 * @pattern: File or path name to list; may contain wildcards * and ?
 *
 * List directory contents. This may actually be a sequence of lists as the
 * pattern may refer to several directories.
 *
 * Return:
 *  0 - OK;
 * -1 - Error, e.g. while reading data from device
 */
int file_fat_ls(const char *pattern)
{
	struct wc_fileinfo wfi;

	/* Prepare file info for root directory */
	wfi.reference = 0;
	wfi.file_size = 0;
	wfi.file_type = WC_TYPE_DIRECTORY;
	wfi.pattern = pattern;
	wfi.file_name[0] = '\0';

	return wildcard_ls(&wfi, &fat_ops);
}

/**
 * file_fat_read_at() - Read the given file with up to maxsize bytes.
 * @pattern: file name; may contain wildcards, but must match uniquely
 * @pos:     Start reading at pos (i.e. skip pos bytes at beginning of file)
 * @buffer:  Pointer to buffer where to store data
 * @maxsize: Maximum number of bytes to read (0: whole file)
 * @actread: Number of actually read bytes
 *
 * Return:
 * Error code (<0) or 0 for success
 */
int file_fat_read_at(const char *pattern, loff_t pos, void *buffer,
		     loff_t maxsize, loff_t *actread)
{
	struct wc_fileinfo wfi;

	/* Prepare file info for root directory */
	wfi.reference = 0;
	wfi.file_size = 0;
	wfi.file_type = WC_TYPE_DIRECTORY;
	wfi.pattern = pattern;
	wfi.file_name[0] = '\0';

	return wildcard_read_at(&wfi, &fat_ops, buffer, pos, maxsize, actread);
}

/**
 * file_fat_read() - Read the given file with up to maxsize bytes.
 * @pattern: file name; may contain wildcards, but must match uniquely
 * @buffer:  Pointer to buffer where to store data
 * @maxsize: Maximum number of bytes to read (0: whole file)
 *
 * Return:
 * Error code (<0) or number of read bytes
 */
int file_fat_read(const char *pattern, void *buffer, int maxsize)
{
	loff_t actread;
	int err;

	err = file_fat_read_at(pattern, 0, buffer, maxsize, &actread);
	if (err)
		return err;

	return actread;
}

/**
 * fat_set_blk_dev() - Check device and initialize
 * @dev_desc: Device description
 * @part_no:  Partition number
 *
 * Check device and initialize device specific data (FAT type, etc.)
 *
 * Return:
 *  0 - OK, FAT filesystem initialized;
 * -1 - Error, e.g. no FAT filesystem, error reading data from device, etc.
 */
int fat_set_blk_dev(struct blk_desc *dev_desc, struct disk_partition *info)
{
	struct boot_sector *bs;
	__u32 clusters;
	__u64 data_sect, fat_entries;
	struct volume_info *vistart;
	struct fsdata *mydata = &myfsdata;
	ALLOC_CACHE_ALIGN_BUFFER(unsigned char, buffer, dev_desc->blksz);

	cur_dev = dev_desc;
	cur_part_info = *info;

	/* Make sure it has a valid FAT header */
	if (disk_read(0, 1, buffer) != 1)
		goto fail;

	/* Check if it's actually a DOS volume */
	if (memcmp(buffer + DOS_BOOT_MAGIC_OFFSET, "\x55\xAA", 2))
		goto fail;

	/* Extract the data that we need for accessing the file system */
	bs = (struct boot_sector *)buffer;

	/* Get size of device (in sectors) */
	mydata->sectors = (bs->sectors[1] << 8) + bs->sectors[0];
	if (mydata->sectors == 0)
		mydata->sectors = FAT2CPU32(bs->total_sect);

	/* Get size of a sector (in bytes) */
	mydata->sect_size = (bs->sector_size[1] << 8) + bs->sector_size[0];
	if (mydata->sect_size != cur_part_info.blksz) {
		printf("Error: FAT sector size mismatch (fs=%hu, dev=%lu)\n",
		       mydata->sect_size, cur_part_info.blksz);
		goto fail;
	}
	/* FAT allows 512 to 4096 bytes, a sector must fit the dir buffer */
	if (!is_power_of_2(mydata->sect_size) || (mydata->sect_size < 512)
	    || (mydata->sect_size > 4096)
	    || (mydata->sect_size > CONFIG_SYS_FAT_PRELOAD_DIR))
		goto fail;

	/* Get size of a cluster (in sectors) */
	mydata->clust_size = bs->cluster_size;
	if (!is_power_of_2(mydata->clust_size))
		goto fail;

	/* The first FAT starts behind the reserved sectors */
	mydata->fat_sect = FAT2CPU16(bs->reserved);
	if (!mydata->fat_sect || !bs->fats)
		goto fail;

	/* Get the size of a FAT (in sectors); only the FAT32 boot sector has
	   no 16 bit FAT size, FAT12 and FAT16 are told apart further below */
	mydata->fat_length = FAT2CPU16(bs->fat_length);
	if (mydata->fat_length == 0) {
		vistart = (struct volume_info *)
			                 (buffer + sizeof(struct boot_sector));
		mydata->fat_length = FAT2CPU32(bs->fat32_length);
		mydata->fatsize = 32;
	} else {
		vistart = (struct volume_info *)&(bs->fat32_length);
		mydata->fatsize = 16;
	}
	if (!mydata->fat_length)
		goto fail;

	/* Get beginning of root directory; 64 bit as the boot sector values
	   may describe a layout beyond the device */
	data_sect = (__u64)mydata->fat_length * bs->fats + mydata->fat_sect;
	mydata->rootdir_sect = data_sect;

	/* Get the size of the root directory (in sectors); in case of FAT32,
	   rootdir_length is zero as the root directory is located in the data
	   region and can grow arbitrarily. */
	mydata->rootdir_length = 0;
	if (mydata->fatsize != 32) {
		__u32 bytes = ((bs->dir_entries[1] << 8) + bs->dir_entries[0])
			* sizeof(struct dir_entry);

		/* A partial sector would shift the data region */
		if (bytes % mydata->sect_size)
			goto fail;
		mydata->rootdir_length = bytes / mydata->sect_size;
	}

	/* Get the beginning of the data region */
	data_sect += mydata->rootdir_length;
	if (data_sect >= mydata->sectors)
		goto fail;
	mydata->data_sect = data_sect;

	/* Get the size of the data region (in sectors) */
	mydata->data_length = mydata->sectors - mydata->data_sect;

	/* Get beginning of root directory if located in data region */
	mydata->rootdir_clust = 0;
	if (mydata->fatsize == 32)
		mydata->rootdir_clust = FAT2CPU32(bs->root_cluster);
	/* Get number of clusters */
	clusters = mydata->data_length / mydata->clust_size;

	/* Get FAT type. The boot sector layout tells FAT32 from FAT12/16,
	   as tools create FAT32 below 65526 clusters, too. A FAT12/16 file
	   system with up to 4084 clusters is FAT12, above is FAT16. FAT16
	   can address 65525 clusters, FAT32 (despite the name) only uses 28
	   bit FAT entries and can address 268435445 clusters. */
	mydata->fatbuf_sectors = CONFIG_SYS_FAT_PRELOAD_FAT/mydata->sect_size;
	if (mydata->fatbuf_sectors < 3)
		mydata->fatbuf_sectors = 3;
	mydata->fatbuf_entries = mydata->sect_size;
	if (mydata->fatsize == 32) {
		if (clusters > 268435445)
			goto fail;
		mydata->eof = 0x0FFFFFF8;
		mydata->fatbuf_entries *= mydata->fatbuf_sectors;
		mydata->fatbuf_entries /= 4;
	} else if (clusters <= 4084) {
		mydata->fatsize = 12;
		mydata->eof = 0xFF8;
		mydata->fatbuf_sectors /= 3;
		mydata->fatbuf_entries *= mydata->fatbuf_sectors * 2;
		mydata->fatbuf_sectors *= 3;
	} else {
		if (clusters > 65525)
			clusters = 65525;
		mydata->eof = 0xFFF8;
		mydata->fatbuf_entries *= mydata->fatbuf_sectors;
		mydata->fatbuf_entries /= 2;
	}
	mydata->fatbufnum = (__u32)-1;
	mydata->fatbuf = fat_buffer;
	mydata->dirbuf = dir_buffer;
	mydata->max_cluster = clusters + 2;

	/* The FAT may be too short for all clusters of the data region */
	fat_entries = (__u64)mydata->fat_length * mydata->sect_size * 8;
	do_div(fat_entries, mydata->fatsize);
	if (mydata->max_cluster > fat_entries)
		mydata->max_cluster = fat_entries;

	/* Clusters behind the partition would be read from the next one; the
	   FAT type stays as the boot sector describes it. A partition size of
	   zero is unknown, not empty. */
	if (cur_part_info.size && (mydata->sectors > cur_part_info.size)) {
		__u64 part_clusters;

		printf("Warning: FAT file system is larger than its partition\n");
		if (data_sect >= cur_part_info.size)
			goto fail;
		part_clusters = cur_part_info.size - data_sect;
		do_div(part_clusters, mydata->clust_size);
		if (mydata->max_cluster > part_clusters + 2)
			mydata->max_cluster = part_clusters + 2;
	}

	/* The FAT32 root directory is a cluster chain in the data region */
	if ((mydata->fatsize == 32) && ((mydata->rootdir_clust < 2)
	    || (mydata->rootdir_clust >= mydata->max_cluster)))
		goto fail;

	/* Get volume name from volume information */
	mydata->volume_name[0] = '\0';
	if (vistart->ext_boot_sign == 0x29)
		get_shortname(mydata->volume_name, vistart->volume_label, 0);
	if (mydata->volume_name[0] == '\0')
		strcpy(mydata->volume_name, FAT_DEF_VOLUME);

	return 0;

fail:
	cur_dev = NULL;
	return -1;
}

/**
 * fat_fus_get_dev() - Get the device and partition of the current mount
 * @info: Set to the partition of the current mount
 *
 * Return:
 * Device of the current mount; NULL if no FAT file system is mounted
 */
struct blk_desc *fat_fus_get_dev(struct disk_partition **info)
{
	*info = &cur_part_info;

	return cur_dev;
}

/**
 * file_fat_detectfs() - Show information

 * Show information on current device and FAT filesystem.

 * Return:
 * 0 - OK;
 * 1 - No current device
 */
int file_fat_detectfs(void)
{
	if (cur_dev == NULL) {
		puts("No current device\n");
		return 1;
	}

	printf("FAT Device %d:\n", cur_dev->devnum);
	dev_print(cur_dev);

	printf("Partition %d:\n", cur_part_nr);
	printf("  Filesystem: FAT%u\n", myfsdata.fatsize);
	printf("  Volume name: %s\n", myfsdata.volume_name);

	/* We could additionally search the root directory for the volume
	   name, and show both if they differ, but is it worth it? */

	return 0;
}

int fat_read_file(const char *pattern, void *buffer, loff_t offset,
		  loff_t len, loff_t *actread)
{
	return file_fat_read_at(pattern, offset, buffer, len, actread);
}

int fat_exists(const char *pattern)
{
	struct wc_fileinfo wfi;

	/* Prepare file info for root directory */
	wfi.reference = 0;
	wfi.file_size = 0;
	wfi.file_type = WC_TYPE_DIRECTORY;
	wfi.pattern = pattern;
	wfi.file_name[0] = '\0';

	return wildcard_exists(&wfi, &fat_ops);
}

int fat_size(const char *filename, loff_t *size)
{
	return file_fat_read_at(filename, 0, NULL, 0, size);
}

void fat_close(void)
{
}
