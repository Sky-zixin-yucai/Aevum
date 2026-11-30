#ifndef FORTUNA_FORTUNAFS_H
#define FORTUNA_FORTUNAFS_H

#include "types.h"

/* Mount an FFS image under prefix; returns file count or a negative error. */
int fortunafs_mount(const char *prefix);

#endif
