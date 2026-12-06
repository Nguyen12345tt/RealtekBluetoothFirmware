//
//  USBDeviceController.hpp
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef USBDeviceController_hpp
#define USBDeviceController_hpp

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/usb/USB.h>
#include <IOKit/usb/StandardUSB.h>
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <libkern/OSKextLib.h>

#include "Hci.h"

typedef struct {
    IOReturn status;
    uint32_t dataLen;
    bool completed;
} InterruptResp;

class USBDeviceController : public OSObject {
    OSDeclareDefaultStructors(USBDeviceController)

public:
    virtual bool init(IOService *client, IOUSBHostDevice *dev);
    virtual void free() override;

    virtual bool initConfiguration();
    virtual bool findInterface();
    virtual bool findPipes();

    IOReturn interruptPipeRead(void *buf, uint32_t buf_size, uint32_t *size, uint32_t timeout);
    IOReturn sendHCIRequest(HciCommandHdr *cmd, uint32_t timeout);
    IOReturn bulkPipeRead(void *buf, uint32_t buf_size, uint32_t *size, uint32_t timeout);
    IOReturn bulkWrite(const void *data, uint32_t length, uint32_t timeout);

    const char *stringFromReturn(IOReturn code);

    static bool hasBluetoothHCIInterface(IOUSBHostDevice *device);
    static void interruptHandler(void *owner, void *parameter, IOReturn status, uint32_t bytesTransferred);

private:
    static bool interfaceHasInterruptInEndpoint(const StandardUSB::ConfigurationDescriptor *configDesc,
                                                const StandardUSB::InterfaceDescriptor *ifDesc);

    IOUSBHostDevice *m_pDevice {NULL};
    IOService *m_pClient {NULL};
    IOUSBHostInterface *m_pInterface {NULL};

    IOUSBHostPipe *m_pInterruptReadPipe {NULL};
    IOUSBHostPipe *m_pBulkWritePipe {NULL};
    IOUSBHostPipe *m_pBulkReadPipe {NULL};

    IOLock *_hciLock {NULL};
    IOBufferMemoryDescriptor *mReadBuffer {NULL};
    InterruptResp m_interruptResp {};
};

#endif /* USBDeviceController_hpp */
