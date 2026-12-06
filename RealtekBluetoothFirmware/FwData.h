//
//  FwData.h
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by qcwap / zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef FwData_h
#define FwData_h

#include <string.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/zlib.h>
#include "zutil.h"

struct FwDesc {
    const char *name;
    const unsigned char *var;
    const long int size;
    const long int orig_size;
};

#define RTBT_FW(fw_name, fw_var, fw_size, fw_orig_size) \
    .name = fw_name, .var = fw_var, .size = fw_size, .orig_size = fw_orig_size

extern const struct FwDesc fwList[];
extern const int fwNumber;

static inline const struct FwDesc *findFWDescByName(const char *name)
{
    if (!name) {
        return NULL;
    }
    for (int i = 0; i < fwNumber; i++) {
        if (strcmp(fwList[i].name, name) == 0) {
            return &fwList[i];
        }
    }
    return NULL;
}

static inline bool uncompressFirmware(unsigned char *dest, uint *destLen, const unsigned char *source, uint sourceLen)
{
    z_stream stream;
    int err;

    bzero(&stream, sizeof(stream));
    stream.next_in = (Bytef *)source;
    stream.avail_in = sourceLen;
    stream.next_out = dest;
    stream.avail_out = *destLen;
    stream.zalloc = zcalloc;
    stream.zfree = zcfree;

    err = inflateInit(&stream);
    if (err != Z_OK) {
        return false;
    }
    err = inflate(&stream, Z_FINISH);
    if (err != Z_STREAM_END) {
        inflateEnd(&stream);
        return false;
    }
    *destLen = (uint)stream.total_out;

    err = inflateEnd(&stream);
    return err == Z_OK;
}

static inline OSData *decompressFWDesc(const struct FwDesc *desc)
{
    if (!desc || desc->size <= 0 || desc->orig_size <= 0) {
        return NULL;
    }
    uint allocBytes = (uint)desc->orig_size;
    uint actualBytes = allocBytes;
    unsigned char *rawBuf = (unsigned char *)IOMalloc(allocBytes);
    if (!rawBuf) {
        return NULL;
    }
    if (!uncompressFirmware(rawBuf, &actualBytes, desc->var, (uint)desc->size)) {
        IOFree(rawBuf, allocBytes);
        return NULL;
    }
    OSData *fwData = OSData::withBytes(rawBuf, actualBytes);
    IOFree(rawBuf, allocBytes);
    return fwData;
}

#endif /* FwData_h */
