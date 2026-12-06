//
//  zutil.h
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by qcwap / zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef zutil_h
#define zutil_h

#include <IOKit/IOLib.h>
#include <IOKit/IOTypes.h>

#ifdef __cplusplus
extern "C" {
#endif

void *zcalloc(void *opaque, uint items, uint size);
void zcfree(void *opaque, void *ptr);

#ifdef __cplusplus
}
#endif

#endif /* zutil_h */
