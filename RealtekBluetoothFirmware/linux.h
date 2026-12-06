//
//  linux.h
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef linux_h
#define linux_h

#include <IOKit/IOTypes.h>
#include <libkern/OSByteOrder.h>
#include <string.h>

typedef UInt8  u8;
typedef UInt16 u16;
typedef UInt32 u32;
typedef UInt64 u64;

typedef u8  __u8;
typedef u16 __u16;
typedef u32 __u32;
typedef u64 __u64;

typedef __u16 __le16;
typedef __u32 __le32;
typedef __u64 __le64;

typedef SInt8  s8;
typedef SInt16 s16;
typedef SInt32 s32;
typedef SInt64 s64;

typedef s8  __s8;
typedef s16 __s16;
typedef s32 __s32;
typedef s64 __s64;

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif

static inline u16 le16_to_cpu(__le16 val)
{
    return OSSwapLittleToHostInt16(val);
}

static inline u32 le32_to_cpu(__le32 val)
{
    return OSSwapLittleToHostInt32(val);
}

static inline __le16 cpu_to_le16(u16 val)
{
    return OSSwapHostToLittleInt16(val);
}

static inline __le32 cpu_to_le32(u32 val)
{
    return OSSwapHostToLittleInt32(val);
}

static inline u16 get_unaligned_le16(const void *p)
{
    __le16 tmp;
    memcpy(&tmp, p, sizeof(tmp));
    return OSSwapLittleToHostInt16(tmp);
}

static inline u32 get_unaligned_le32(const void *p)
{
    __le32 tmp;
    memcpy(&tmp, p, sizeof(tmp));
    return OSSwapLittleToHostInt32(tmp);
}

#endif /* linux_h */
