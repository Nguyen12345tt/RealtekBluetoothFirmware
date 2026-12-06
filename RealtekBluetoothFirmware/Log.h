//
//  Log.h
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef Log_h
#define Log_h

#include <IOKit/IOLib.h>

#define RTLog(fmt, x...) \
    do { \
        IOLog("RealtekBluetoothFirmware: " fmt, ##x); \
    } while (0)

#endif /* Log_h */
