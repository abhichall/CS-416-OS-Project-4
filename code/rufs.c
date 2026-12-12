/*
 *  Copyright (C) 2023 CS416 Rutgers CS
 *	Tiny File System
 *	File:	rufs.c
 *
 */

#define FUSE_USE_VERSION 26

#include <fuse.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <sys/time.h>
#include <libgen.h>
#include <limits.h>

#include "block.h"
#include "rufs.h"

char diskfile_path[PATH_MAX];

static struct superblock superblock;

enum
{
	ROOT_INO = 0,
	INODES_PER_BLOCK = BLOCK_SIZE / sizeof(struct inode),
	INODE_TABLE_BLOCKS = (MAX_INUM + INODES_PER_BLOCK - 1) / INODES_PER_BLOCK,
	// The supplied block driver creates a 32 MiB image.
	DISK_BLOCKS = 32 * 1024 * 1024 / BLOCK_SIZE,
	DATA_START_BLOCK = 3 + INODE_TABLE_BLOCKS,
	DATA_BLOCKS = DISK_BLOCKS - DATA_START_BLOCK
};

_Static_assert(MAX_INUM <= BLOCK_SIZE * 8, "inode bitmap must fit in one block");
_Static_assert(DATA_BLOCKS > 0 && DATA_BLOCKS <= MAX_DNUM &&
				   DATA_BLOCKS <= BLOCK_SIZE * 8,
			   "invalid data region");

static int read_block(int block, void *buffer)
{
	return bio_read(block, buffer) == BLOCK_SIZE ? 0 : -EIO;
}

static int write_block(int block, const void *buffer)
{
	return bio_write(block, buffer) == BLOCK_SIZE ? 0 : -EIO;
}

static int allocate_bitmap_slot(int block, int limit)
{
	unsigned char bitmap[BLOCK_SIZE];
	int status = read_block(block, bitmap);
	if (status < 0)
		return status;

	for (int slot = 0; slot < limit; slot++)
	{
		if (get_bitmap(bitmap, slot))
			continue;

		set_bitmap(bitmap, slot);
		status = write_block(block, bitmap);
		return status < 0 ? status : slot;
	}

	return -ENOSPC;
}

static int release_bitmap_slot(int block, int slot, int limit)
{
	unsigned char bitmap[BLOCK_SIZE];
	if (slot < 0 || slot >= limit)
		return -EINVAL;

	int status = read_block(block, bitmap);
	if (status < 0)
		return status;

	unset_bitmap(bitmap, slot);
	return write_block(block, bitmap);
}

int get_avail_ino(void)
{
	return allocate_bitmap_slot(superblock.i_bitmap_blk, superblock.max_inum);
}

int get_avail_blkno(void)
{
	int slot = allocate_bitmap_slot(superblock.d_bitmap_blk, superblock.max_dnum);
	// Inodes store absolute numbs
	return slot < 0 ? slot : (int)superblock.d_start_blk + slot;
}

int release_ino(uint16_t ino)
{
	if (ino == ROOT_INO)
		return -EINVAL;
	return release_bitmap_slot(superblock.i_bitmap_blk, ino, superblock.max_inum);
}

int release_blkno(int block)
{
	return release_bitmap_slot(superblock.d_bitmap_blk,
							   block - (int)superblock.d_start_blk,
							   superblock.max_dnum);
}

int readi(uint16_t ino, struct inode *inode)
{
	unsigned char buffer[BLOCK_SIZE];
	if (ino >= superblock.max_inum)
		return -EINVAL;

	int block = superblock.i_start_blk + ino / INODES_PER_BLOCK;
	size_t offset = (ino % INODES_PER_BLOCK) * sizeof(*inode);
	int status = read_block(block, buffer);
	if (status < 0)
		return status;

	memcpy(inode, buffer + offset, sizeof(*inode));
	return 0;
}

int writei(uint16_t ino, struct inode *inode)
{
	unsigned char buffer[BLOCK_SIZE];
	if (ino >= superblock.max_inum)
		return -EINVAL;

	int block = superblock.i_start_blk + ino / INODES_PER_BLOCK;
	size_t offset = (ino % INODES_PER_BLOCK) * sizeof(*inode);
	int status = read_block(block, buffer);
	if (status < 0)
		return status;

	memcpy(buffer + offset, inode, sizeof(*inode));
	return write_block(block, buffer);
}

/*
 * directory operations
 */
enum
{
	DIR_SLOTS = BLOCK_SIZE / sizeof(struct dirent),
	DIRECT_POINTERS = sizeof(((struct inode *)0)->direct_ptr) / sizeof(int),
	MAX_NAME_LENGTH = sizeof(((struct dirent *)0)->name)
};

int dir_find(uint16_t ino, const char *fname, size_t name_len, struct dirent *dirent)
{
	if (name_len > MAX_NAME_LENGTH)
		return -ENAMETOOLONG;

	struct inode directory;
	int status = readi(ino, &directory);
	if (status < 0)
		return status;
	if (!directory.valid)
		return -ENOENT;
	if (directory.type != S_IFDIR)
		return -ENOTDIR;

	for (int i = 0; i < DIRECT_POINTERS; i++)
	{
		if (!directory.direct_ptr[i])
			continue;

		unsigned char block[BLOCK_SIZE];
		status = read_block(directory.direct_ptr[i], block);
		if (status < 0)
			return status;

		for (int slot = 0; slot < DIR_SLOTS; slot++)
		{
			struct dirent entry;
			memcpy(&entry, block + slot * sizeof(entry), sizeof(entry));
			if (entry.valid && entry.len == name_len &&
				memcmp(entry.name, fname, name_len) == 0)
			{
				*dirent = entry;
				return 0;
			}
		}
	}
	return -ENOENT;
}

int dir_add(struct inode dir_inode, uint16_t f_ino, const char *fname, size_t name_len)
{
	if (name_len > MAX_NAME_LENGTH)
		return -ENAMETOOLONG;
	if (!name_len || memchr(fname, '/', name_len))
		return -EINVAL;

	struct dirent entry;
	int status = dir_find(dir_inode.ino, fname, name_len, &entry);
	if (status != -ENOENT)
		return status == 0 ? -EEXIST : status;
	if (!dir_inode.valid || dir_inode.type != S_IFDIR)
		return -ENOTDIR;

	unsigned char block[BLOCK_SIZE];
	int free_pointer = -1;
	int free_slot = -1;
	int block_number = 0;
	for (int i = 0; i < DIRECT_POINTERS && free_slot < 0; i++)
	{
		if (!dir_inode.direct_ptr[i])
		{
			if (free_pointer < 0)
				free_pointer = i;
			continue;
		}
		block_number = dir_inode.direct_ptr[i];
		status = read_block(block_number, block);
		if (status < 0)
			return status;
		for (int slot = 0; slot < DIR_SLOTS; slot++)
		{
			memcpy(&entry, block + slot * sizeof(entry), sizeof(entry));
			if (!entry.valid)
			{
				free_slot = slot;
				break;
			}
		}
	}

	int new_block = free_slot < 0;
	if (new_block)
	{
		if (free_pointer < 0)
			return -ENOSPC;
		block_number = get_avail_blkno();
		if (block_number < 0)
			return block_number;
		memset(block, 0, sizeof(block));
		free_slot = 0;
		dir_inode.direct_ptr[free_pointer] = block_number;
		dir_inode.size += BLOCK_SIZE;
	}

	size_t offset = free_slot * sizeof(entry);
	struct dirent previous;
	memcpy(&previous, block + offset, sizeof(previous));
	entry = (struct dirent){.ino = f_ino, .valid = 1, .len = name_len};
	memcpy(entry.name, fname, name_len);
	memcpy(block + offset, &entry, sizeof(entry));

	status = write_block(block_number, block);
	if (status == 0)
	{
		dir_inode.vstat.st_mtime = dir_inode.vstat.st_ctime = time(NULL);
		status = writei(dir_inode.ino, &dir_inode);
	}
	if (status < 0)
	{
		if (new_block)
			release_blkno(block_number);
		else
		{
			memcpy(block + offset, &previous, sizeof(previous));
			write_block(block_number, block);
		}
	}
	return status;
}

int dir_remove(struct inode dir_inode, const char *fname, size_t name_len)
{

	// Step 1: Read dir_inode's data block and checks each directory entry of dir_inode

	// Step 2: Check if fname exist

	// Step 3: If exist, then remove it from dir_inode's data block and write to disk

	return 0;
}

/*
 * namei operation
 */
int get_node_by_path(const char *path, uint16_t ino, struct inode *inode)
{
	int status = readi(ino, inode);
	if (status < 0)
		return status;
	if (!inode->valid)
		return -ENOENT;

	while (*path)
	{
		if (inode->type != S_IFDIR)
			return -ENOTDIR;
		if (*path == '/')
		{
			path++;
			continue;
		}
		size_t length = strcspn(path, "/");
		struct dirent entry;
		status = dir_find(inode->ino, path, length, &entry);
		if (status < 0)
			return status;
		status = readi(entry.ino, inode);
		if (status < 0)
			return status;
		if (!inode->valid)
			return -ENOENT;
		path += length;
	}
	return 0;
}

/*
 * Make file system
 */
int rufs_mkfs(void)
{
	unsigned char buffer[BLOCK_SIZE] = {0};
	struct inode root = {0};

	dev_init(diskfile_path);
	superblock = (struct superblock){
		.magic_num = MAGIC_NUM,
		.max_inum = MAX_INUM,
		.max_dnum = DATA_BLOCKS,
		.i_bitmap_blk = 1,
		.d_bitmap_blk = 2,
		.i_start_blk = 3,
		.d_start_blk = DATA_START_BLOCK};

	set_bitmap(buffer, ROOT_INO);
	int status = write_block(superblock.i_bitmap_blk, buffer);
	if (status < 0)
		return status;

	memset(buffer, 0, sizeof(buffer));
	status = write_block(superblock.d_bitmap_blk, buffer);
	if (status < 0)
		return status;

	// zero fills img
	root.ino = ROOT_INO;
	root.valid = 1;
	root.type = S_IFDIR;
	root.link = 2;
	root.vstat.st_ino = ROOT_INO;
	root.vstat.st_mode = S_IFDIR | 0755;
	root.vstat.st_nlink = root.link;
	root.vstat.st_uid = getuid();
	root.vstat.st_gid = getgid();
	root.vstat.st_atime = root.vstat.st_mtime = root.vstat.st_ctime = time(NULL);
	status = writei(ROOT_INO, &root);
	if (status < 0)
		return status;

	// publish block
	memcpy(buffer, &superblock, sizeof(superblock));
	return write_block(0, buffer);
}

static int load_superblock(void)
{
	unsigned char buffer[BLOCK_SIZE];
	int status = read_block(0, buffer);
	if (status < 0)
		return status;

	memcpy(&superblock, buffer, sizeof(superblock));
	if (superblock.magic_num != MAGIC_NUM ||
		superblock.max_inum != MAX_INUM ||
		superblock.max_dnum != DATA_BLOCKS ||
		superblock.i_bitmap_blk != 1 ||
		superblock.d_bitmap_blk != 2 ||
		superblock.i_start_blk != 3 ||
		superblock.d_start_blk != DATA_START_BLOCK)
		return -EINVAL;

	struct inode root;
	status = readi(ROOT_INO, &root);
	if (status < 0)
		return status;

	return root.valid && root.ino == ROOT_INO &&
				   S_ISDIR(root.vstat.st_mode)
			   ? 0
			   : -EINVAL;
}

/*
 * FUSE file operations
 */
static void *rufs_init(struct fuse_conn_info *conn)
{
	struct stat image;
	int status;

	if (stat(diskfile_path, &image) == 0)
	{
		if (!S_ISREG(image.st_mode) ||
			image.st_size != (off_t)DISK_BLOCKS * BLOCK_SIZE)
			status = -EINVAL;
		else
			status = dev_open(diskfile_path) == 0 ? load_superblock() : -EIO;
	}
	else
	{
		status = errno == ENOENT ? rufs_mkfs() : -errno;
	}

	if (status < 0)
	{
		fprintf(stderr, "RUFS: cannot initialize %s: %s\n",
				diskfile_path, strerror(-status));
		dev_close();
		exit(EXIT_FAILURE);
	}

	return NULL;
}

static void rufs_destroy(void *userdata)
{
	dev_close();
}

static int rufs_getattr(const char *path, struct stat *stbuf)
{
	struct inode inode;
	int status = get_node_by_path(path, ROOT_INO, &inode);
	if (status < 0)
		return status;

	*stbuf = inode.vstat;
	stbuf->st_ino = inode.ino;
	stbuf->st_size = inode.size;
	stbuf->st_nlink = inode.link;
	stbuf->st_blksize = BLOCK_SIZE;
	return 0;
}

static int rufs_opendir(const char *path, struct fuse_file_info *fi)
{
	struct inode inode;
	int status = get_node_by_path(path, ROOT_INO, &inode);
	return status < 0 ? status : (inode.type == S_IFDIR ? 0 : -ENOTDIR);
}

static int rufs_readdir(const char *path, void *buffer, fuse_fill_dir_t filler, off_t offset, struct fuse_file_info *fi)
{
	struct inode inode;
	int status = get_node_by_path(path, ROOT_INO, &inode);
	if (status < 0)
		return status;
	if (inode.type != S_IFDIR)
		return -ENOTDIR;
	if (offset < 0)
		return -EINVAL;

	if (offset == 0 && filler(buffer, ".", NULL, 1))
		return 0;
	if (offset <= 1 && filler(buffer, "..", NULL, 2))
		return 0;

	for (int i = 0; i < DIRECT_POINTERS; i++)
	{
		if (!inode.direct_ptr[i])
			continue;

		unsigned char block[BLOCK_SIZE];
		status = read_block(inode.direct_ptr[i], block);
		if (status < 0)
			return status;

		for (int slot = 0; slot < DIR_SLOTS; slot++)
		{
			off_t position = 2 + i * DIR_SLOTS + slot;
			if (position < offset)
				continue;

			struct dirent entry;
			memcpy(&entry, block + slot * sizeof(entry), sizeof(entry));
			if (!entry.valid)
				continue;
			if (entry.len > sizeof(entry.name))
				return -EIO;

			char name[MAX_NAME_LENGTH + 1];
			memcpy(name, entry.name, entry.len);
			name[entry.len] = 0;
			if (filler(buffer, name, NULL, position + 1))
				return 0;
		}
	}
	return 0;
}

static int create_node(const char *path, mode_t mode, mode_t type)
{
	struct stat existing;
	int status = rufs_getattr(path, &existing);
	if (status != -ENOENT)
		return status == 0 ? -EEXIST : status;

	const char *slash = strrchr(path, '/');
	if (!slash || !slash[1])
		return -EINVAL;

	char parent_path[PATH_MAX];
	size_t parent_length = slash == path ? 1 : (size_t)(slash - path);
	if (parent_length >= sizeof(parent_path))
		return -ENAMETOOLONG;
	memcpy(parent_path, path, parent_length);
	parent_path[parent_length] = 0;

	struct inode parent;
	status = get_node_by_path(parent_path, ROOT_INO, &parent);
	if (status < 0)
		return status;
	if (parent.type != S_IFDIR)
		return -ENOTDIR;

	int ino = get_avail_ino();
	if (ino < 0)
		return ino;

	struct inode inode = {0};
	inode.ino = ino;
	inode.valid = 1;
	inode.type = type;
	inode.link = type == S_IFDIR ? 2 : 1;
	inode.vstat.st_mode = type | (mode & 07777);
	inode.vstat.st_uid = getuid();
	inode.vstat.st_gid = getgid();
	inode.vstat.st_atime = inode.vstat.st_mtime = inode.vstat.st_ctime = time(NULL);

	status = writei(ino, &inode);
	if (status == 0)
	{
		if (type == S_IFDIR)
			parent.link++;
		status = dir_add(parent, ino, slash + 1, strlen(slash + 1));
	}
	if (status < 0)
		release_ino(ino);

	return status;
}

static int rufs_mkdir(const char *path, mode_t mode)
{
	return create_node(path, mode, S_IFDIR);
}

static int rufs_rmdir(const char *path)
{

	// Step 1: Use dirname() and basename() to separate parent directory path and target directory name

	// Step 2: Call get_node_by_path() to get inode of target directory

	// Step 3: Clear data block bitmap of target directory

	// Step 4: Clear inode bitmap and its data block

	// Step 5: Call get_node_by_path() to get inode of parent directory

	// Step 6: Call dir_remove() to remove directory entry of target directory in its parent directory

	return 0;
}

static int rufs_releasedir(const char *path, struct fuse_file_info *fi)
{
	// For this project, you don't need to fill this function
	// But DO NOT DELETE IT!
	return 0;
}

static int rufs_create(const char *path, mode_t mode, struct fuse_file_info *fi)
{
	return create_node(path, mode, S_IFREG);
}

static int rufs_open(const char *path, struct fuse_file_info *fi)
{
	struct inode inode;
	int status = get_node_by_path(path, ROOT_INO, &inode);
	return status < 0 ? status : (inode.type == S_IFREG ? 0 : -EISDIR);
}

static int load_file(const char *path, off_t offset, struct inode *inode)
{
	if (offset < 0)
		return -EINVAL;
	int status = get_node_by_path(path, ROOT_INO, inode);
	if (status < 0)
		return status;
	if (inode->type != S_IFREG)
		return -EISDIR;
	return inode->size > DIRECT_POINTERS * BLOCK_SIZE ? -EIO : 0;
}

static int rufs_read(const char *path, char *buffer, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct inode inode;
	int status = load_file(path, offset, &inode);
	if (status < 0)
		return status;
	if (offset >= inode.size)
		return 0;
	if (size > inode.size - offset)
		size = inode.size - offset;

	size_t done = 0;
	while (done < size)
	{
		int number = inode.direct_ptr[offset / BLOCK_SIZE];
		size_t start = offset % BLOCK_SIZE;
		size_t count = BLOCK_SIZE - start;
		if (count > size - done)
			count = size - done;

		if (!number)
			memset(buffer + done, 0, count);
		else
		{
			char block[BLOCK_SIZE];
			status = read_block(number, block);
			if (status < 0)
				return done ? (int)done : status;
			memcpy(buffer + done, block + start, count);
		}
		done += count;
		offset += count;
	}
	return done;
}

static int rufs_write(const char *path, const char *buffer, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct inode inode;
	int status = load_file(path, offset, &inode);
	if (status < 0 || !size)
		return status;
	if (offset >= DIRECT_POINTERS * BLOCK_SIZE || size > DIRECT_POINTERS * BLOCK_SIZE - offset)
		return -EFBIG;

	size_t done = 0;
	while (done < size)
	{
		int *ptr = &inode.direct_ptr[offset / BLOCK_SIZE];
		int number = *ptr;
		size_t start = offset % BLOCK_SIZE;
		size_t count = BLOCK_SIZE - start;
		if (count > size - done)
			count = size - done;

		char block[BLOCK_SIZE] = {0};
		if (!number)
		{
			number = get_avail_blkno();
			if (number < 0)
				return done ? (int)done : number;
		}
		else if (count != BLOCK_SIZE)
		{
			status = read_block(number, block);
			if (status < 0)
				return done ? (int)done : status;
		}

		memcpy(block + start, buffer + done, count);
		status = write_block(number, block);
		if (status < 0)
		{
			if (!*ptr)
				release_blkno(number);
			return done ? (int)done : status;
		}

		// Persist each completed block before reporting a partial write.
		int allocated = !*ptr;
		*ptr = number;
		if (allocated)
			inode.vstat.st_blocks += BLOCK_SIZE / 512;
		offset += count;
		if (offset > inode.size)
			inode.size = offset;
		inode.vstat.st_size = inode.size;
		inode.vstat.st_mtime = inode.vstat.st_ctime = time(NULL);
		status = writei(inode.ino, &inode);
		if (status < 0)
		{
			if (allocated)
				release_blkno(number);
			return done ? (int)done : status;
		}
		done += count;
	}
	return done;
}

static int rufs_unlink(const char *path)
{

	// Step 1: Use dirname() and basename() to separate parent directory path and target file name

	// Step 2: Call get_node_by_path() to get inode of target file

	// Step 3: Clear data block bitmap of target file

	// Step 4: Clear inode bitmap and its data block

	// Step 5: Call get_node_by_path() to get inode of parent directory

	// Step 6: Call dir_remove() to remove directory entry of target file in its parent directory

	return 0;
}

static int rufs_truncate(const char *path, off_t size)
{
	// For this project, you don't need to fill this function
	// But DO NOT DELETE IT!
	return 0;
}

static int rufs_release(const char *path, struct fuse_file_info *fi)
{
	// For this project, you don't need to fill this function
	// But DO NOT DELETE IT!
	return 0;
}

static int rufs_flush(const char *path, struct fuse_file_info *fi)
{
	// For this project, you don't need to fill this function
	// But DO NOT DELETE IT!
	return 0;
}

static int rufs_utimens(const char *path, const struct timespec tv[2])
{
	// For this project, you don't need to fill this function
	// But DO NOT DELETE IT!
	return 0;
}

static struct fuse_operations rufs_ope = {
	.init = rufs_init,
	.destroy = rufs_destroy,

	.getattr = rufs_getattr,
	.readdir = rufs_readdir,
	.opendir = rufs_opendir,
	.releasedir = rufs_releasedir,
	.mkdir = rufs_mkdir,
	.rmdir = rufs_rmdir,

	.create = rufs_create,
	.open = rufs_open,
	.read = rufs_read,
	.write = rufs_write,
	.unlink = rufs_unlink,

	.truncate = rufs_truncate,
	.flush = rufs_flush,
	.utimens = rufs_utimens,
	.release = rufs_release};

int main(int argc, char *argv[])
{
	int fuse_stat;

	getcwd(diskfile_path, PATH_MAX);
	strcat(diskfile_path, "/DISKFILE");

	fuse_stat = fuse_main(argc, argv, &rufs_ope, NULL);

	return fuse_stat;
}
