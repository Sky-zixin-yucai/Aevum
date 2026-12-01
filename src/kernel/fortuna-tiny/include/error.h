#ifndef FORTUNA_TINY_ERROR_H
#define FORTUNA_TINY_ERROR_H

#include "types.h"

enum {
    ERR_OK = 0,
    ERR_INVAL = -1,
    ERR_NO_SPACE = -2,
    ERR_NOT_READY = -3,
    ERR_BUSY = -4,
    ERR_IO = -5,
};

#endif
