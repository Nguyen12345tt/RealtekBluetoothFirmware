//
//  RealtekBluetoothFirmware.hpp
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef RealtekBluetoothFirmware_hpp
#define RealtekBluetoothFirmware_hpp

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/usb/USB.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <libkern/OSKextLib.h>

#include "BtRealtek.hpp"

class RealtekBluetoothFirmware : public IOService {
    OSDeclareDefaultStructors(RealtekBluetoothFirmware)

public:
    bool init(OSDictionary *dictionary = NULL) override;
    void free() override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOService *probe(IOService *provider, SInt32 *score) override;
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;

private:
    void cleanUp();
    void publishReg(bool isSucceed, const char *fwName, const char *hwInfo, uint8_t romVersion);

    BtRealtek *m_pBtRealtek {NULL};
    IOUSBHostDevice *m_pDevice {NULL};
};

#endif /* RealtekBluetoothFirmware_hpp */
