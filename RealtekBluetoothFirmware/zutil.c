//
//  zutil.c
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by qcwap / zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#include "zutil.h"
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct z_mem {
    UInt32 alloc_size;
    UInt8 data[0];
} z_mem;

void *zcalloc(void *opaque, uint items, uint size)
{
    (void)opaque;
    UInt32 payloadSize = items * size;
    UInt32 allocSize = payloadSize + sizeof(z_mem);
    z_mem *zmem = (z_mem *)IOMalloc(allocSize);
    if (!zmem) {
        return NULL;
    }
    bzero(zmem, allocSize);
    zmem->alloc_size = allocSize;
    return (void *)&(zmem->data);
}

void zcfree(void *opaque, void *ptr)
{
    (void)opaque;
    if (!ptr) {
        return;
    }
    UInt32 *skipper = (UInt32 *)ptr - 1;
    z_mem *zmem = (z_mem *)skipper;
    IOFree((void *)zmem, zmem->alloc_size);
}

#ifdef __cplusplus
}
#endif
