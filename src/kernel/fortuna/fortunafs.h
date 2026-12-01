#ifndef FORTUNA_FORTUNAFS_H
#define FORTUNA_FORTUNAFS_H

#include "types.h"

/* Mount an FFS image under prefix; returns file count or a negative error. */
int fortunafs_mount(const char *prefix);

/* Create an empty file at disk/<name>; returns 0 or a negative error. */
int fortunafs_create(const char *path);

/* Remove disk/<name>, compact the root directory and free its inode. */
int fortunafs_remove(const char *path);

/* Rename disk/<name> to disk/<new_name>; the target must not exist. */
int fortunafs_rename(const char *old_path, const char *new_path);

#endif
