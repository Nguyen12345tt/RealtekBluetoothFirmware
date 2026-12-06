//
//  USBDeviceController.cpp
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#include "USBDeviceController.hpp"
#include "Log.h"
#include "Hci.h"

#define super OSObject
OSDefineMetaClassAndStructors(USBDeviceController, OSObject)

#define kReadBufferSize             4096
#define kBTWirelessClass            0xE0
#define kBTWirelessSubClass         0x01
#define kBTWirelessProtocolHCI      0x01

bool USBDeviceController::interfaceHasInterruptInEndpoint(const StandardUSB::ConfigurationDescriptor *configDesc,
                                                          const StandardUSB::InterfaceDescriptor *ifDesc)
{
    if (!configDesc || !ifDesc) {
        return false;
    }
    const StandardUSB::EndpointDescriptor *epDesc = NULL;
    while ((epDesc = StandardUSB::getNextEndpointDescriptor(configDesc, ifDesc, epDesc)) != NULL) {
        uint8_t epDir = StandardUSB::getEndpointDirection(epDesc);
        uint8_t epType = StandardUSB::getEndpointType(epDesc);
        if (epDir == kUSBIn && epType == kUSBInterrupt) {
            return true;
        }
    }
    return false;
}

bool USBDeviceController::hasBluetoothHCIInterface(IOUSBHostDevice *device)
{
    if (!device) {
        return false;
    }
    const StandardUSB::DeviceDescriptor *devDesc = device->getDeviceDescriptor();
    if (!devDesc || devDesc->bNumConfigurations == 0) {
        return false;
    }
    for (uint8_t cfgIdx = 0; cfgIdx < devDesc->bNumConfigurations; cfgIdx++) {
        const StandardUSB::ConfigurationDescriptor *cfgDesc = device->getConfigurationDescriptor(cfgIdx);
        if (!cfgDesc) {
            continue;
        }
        const StandardUSB::InterfaceDescriptor *ifDesc = NULL;
        while ((ifDesc = StandardUSB::getNextInterfaceDescriptor(cfgDesc, ifDesc)) != NULL) {
            if (ifDesc->bInterfaceClass == kBTWirelessClass &&
                ifDesc->bInterfaceSubClass == kBTWirelessSubClass &&
                ifDesc->bInterfaceProtocol == kBTWirelessProtocolHCI &&
                interfaceHasInterruptInEndpoint(cfgDesc, ifDesc)) {
                return true;
            }
        }
    }
    return false;
}

bool USBDeviceController::init(IOService *client, IOUSBHostDevice *dev)
{
    if (!super::init()) {
        return false;
    }
    _hciLock = IOLockAlloc();
    if (!_hciLock) {
        return false;
    }
    mReadBuffer = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionIn, kReadBufferSize);
    if (!mReadBuffer) {
        RTLog("Failed to allocate USB read buffer\n");
        IOLockFree(_hciLock);
        _hciLock = NULL;
        return false;
    }
    if (mReadBuffer->prepare(kIODirectionIn) != kIOReturnSuccess) {
        RTLog("Failed to prepare USB read buffer\n");
        OSSafeReleaseNULL(mReadBuffer);
        IOLockFree(_hciLock);
        _hciLock = NULL;
        return false;
    }
    m_pDevice = dev;
    m_pClient = client;
    return true;
}

void USBDeviceController::free()
{
    if (m_pBulkWritePipe) {
        m_pBulkWritePipe->abort(IOUSBHostIOSource::kAbortSynchronous);
        OSSafeReleaseNULL(m_pBulkWritePipe);
    }
    if (m_pBulkReadPipe) {
        m_pBulkReadPipe->abort(IOUSBHostIOSource::kAbortSynchronous);
        OSSafeReleaseNULL(m_pBulkReadPipe);
    }
    if (m_pInterruptReadPipe) {
        m_pInterruptReadPipe->abort(IOUSBHostIOSource::kAbortSynchronous);
        OSSafeReleaseNULL(m_pInterruptReadPipe);
    }
    if (mReadBuffer) {
        mReadBuffer->complete(kIODirectionIn);
        OSSafeReleaseNULL(mReadBuffer);
    }
    if (_hciLock) {
        IOLockFree(_hciLock);
        _hciLock = NULL;
    }
    if (m_pInterface) {
        if (m_pClient && m_pInterface->isOpen(m_pClient)) {
            m_pInterface->close(m_pClient);
        }
        m_pInterface = NULL;
    }
    m_pClient = NULL;
    m_pDevice = NULL;
    super::free();
}

bool USBDeviceController::initConfiguration()
{
    uint8_t configIndex = 0;
    uint8_t configNum = m_pDevice->getDeviceDescriptor()->bNumConfigurations;
    if (configNum == 0 || configIndex >= configNum) {
        RTLog("Invalid USB configuration count: %u\n", configNum);
        return false;
    }
    const StandardUSB::ConfigurationDescriptor *configDescriptor = m_pDevice->getConfigurationDescriptor(configIndex);
    if (!configDescriptor) {
        RTLog("getConfigurationDescriptor(%u) failed\n", configIndex);
        return false;
    }

    // Check if an HCI interface child already exists (e.g. composite device already configured)
    OSIterator *iterator = m_pDevice->getChildIterator(gIOServicePlane);
    bool hasInterfaceChild = false;
    if (iterator) {
        OSObject *candidate = NULL;
        while ((candidate = iterator->getNextObject()) != NULL) {
            if (OSDynamicCast(IOUSBHostInterface, candidate) != NULL) {
                hasInterfaceChild = true;
                break;
            }
        }
        OSSafeReleaseNULL(iterator);
    }

    if (!hasInterfaceChild) {
        RTLog("Setting USB configuration to %u\n", configDescriptor->bConfigurationValue);
        IOReturn ret = m_pDevice->setConfiguration(configDescriptor->bConfigurationValue);
        if (ret != kIOReturnSuccess) {
            RTLog("setConfiguration(%u) failed: %s (0x%x)\n",
                  configDescriptor->bConfigurationValue, stringFromReturn(ret), ret);
            return false;
        }
    }
    return true;
}

bool USBDeviceController::findInterface()
{
    OSIterator *iterator = m_pDevice->getChildIterator(gIOServicePlane);
    if (!iterator) {
        RTLog("Cannot create child iterator for USB device\n");
        return false;
    }

    IOUSBHostInterface *fallbackInterface = NULL;
    OSObject *candidate = NULL;
    while ((candidate = iterator->getNextObject()) != NULL) {
        IOUSBHostInterface *iface = OSDynamicCast(IOUSBHostInterface, candidate);
        if (!iface) {
            continue;
        }
        const StandardUSB::ConfigurationDescriptor *cfgDesc = iface->getConfigurationDescriptor();
        const StandardUSB::InterfaceDescriptor *ifDesc = iface->getInterfaceDescriptor();
        if (!ifDesc) {
            continue;
        }
        if (ifDesc->bInterfaceClass == kBTWirelessClass &&
            ifDesc->bInterfaceSubClass == kBTWirelessSubClass &&
            ifDesc->bInterfaceProtocol == kBTWirelessProtocolHCI &&
            interfaceHasInterruptInEndpoint(cfgDesc, ifDesc)) {
            m_pInterface = iface;
            RTLog("Found Bluetooth HCI USB interface %u\n", ifDesc->bInterfaceNumber);
            break;
        }
        if (!fallbackInterface && interfaceHasInterruptInEndpoint(cfgDesc, ifDesc)) {
            fallbackInterface = iface;
        }
    }
    OSSafeReleaseNULL(iterator);

    if (!m_pInterface) {
        m_pInterface = fallbackInterface;
    }
    if (!m_pInterface) {
        RTLog("No suitable Bluetooth USB interface found\n");
        return false;
    }
    if (!m_pInterface->open(m_pClient)) {
        RTLog("Failed to open Bluetooth USB interface\n");
        m_pInterface = NULL;
        return false;
    }
    return true;
}

bool USBDeviceController::findPipes()
{
    const StandardUSB::ConfigurationDescriptor *configDescriptor = m_pInterface->getConfigurationDescriptor();
    const StandardUSB::InterfaceDescriptor *interfaceDescriptor = m_pInterface->getInterfaceDescriptor();
    if (!configDescriptor || !interfaceDescriptor) {
        RTLog("USB configuration or interface descriptor is NULL\n");
        return false;
    }

    const StandardUSB::EndpointDescriptor *endpointDescriptor = NULL;
    while ((endpointDescriptor = StandardUSB::getNextEndpointDescriptor(configDescriptor, interfaceDescriptor, endpointDescriptor)) != NULL) {
        uint8_t epDirection = StandardUSB::getEndpointDirection(endpointDescriptor);
        uint8_t epType = StandardUSB::getEndpointType(endpointDescriptor);
        uint8_t epAddr = StandardUSB::getEndpointAddress(endpointDescriptor);

        if (epDirection == kUSBIn && epType == kUSBInterrupt && !m_pInterruptReadPipe) {
            m_pInterruptReadPipe = m_pInterface->copyPipe(epAddr);
            if (!m_pInterruptReadPipe) {
                RTLog("Failed to copy Interrupt IN pipe (0x%02x)\n", epAddr);
                return false;
            }
        } else if (epDirection == kUSBOut && epType == kUSBBulk && !m_pBulkWritePipe) {
            m_pBulkWritePipe = m_pInterface->copyPipe(epAddr);
        } else if (epDirection == kUSBIn && epType == kUSBBulk && !m_pBulkReadPipe) {
            m_pBulkReadPipe = m_pInterface->copyPipe(epAddr);
        }
    }

    if (!m_pInterruptReadPipe) {
        RTLog("Interrupt IN pipe not found on Bluetooth interface\n");
        return false;
    }
    return true;
}

void USBDeviceController::interruptHandler(void *owner, void *parameter, IOReturn status, uint32_t bytesTransferred)
{
    USBDeviceController *controller = OSDynamicCast(USBDeviceController, (OSObject *)owner);
    if (!controller || !parameter) {
        return;
    }
    InterruptResp *resp = (InterruptResp *)parameter;
    IOLockLock(controller->_hciLock);
    resp->status = status;
    resp->dataLen = bytesTransferred;
    resp->completed = true;
    IOLockWakeup(controller->_hciLock, resp, true);
    IOLockUnlock(controller->_hciLock);
}

IOReturn USBDeviceController::interruptPipeRead(void *buf, uint32_t buf_size, uint32_t *size, uint32_t timeout)
{
    if (!m_pInterruptReadPipe) {
        return kIOReturnNotOpen;
    }

    IOLockLock(_hciLock);
    bzero(&m_interruptResp, sizeof(m_interruptResp));
    m_interruptResp.completed = false;
    IOLockUnlock(_hciLock);

    IOUSBHostCompletion comple;
    comple.owner = this;
    comple.action = interruptHandler;
    comple.parameter = &m_interruptResp;

    IOReturn ret = m_pInterruptReadPipe->io(mReadBuffer, (uint32_t)mReadBuffer->getLength(), &comple, 0);
    if (ret == kIOUSBPipeStalled) {
        m_pInterruptReadPipe->clearStall(true);
        ret = m_pInterruptReadPipe->io(mReadBuffer, (uint32_t)mReadBuffer->getLength(), &comple, 0);
    }
    if (ret != kIOReturnSuccess) {
        RTLog("%s io submit failed: %s (0x%x)\n", __FUNCTION__, stringFromReturn(ret), ret);
        return ret;
    }

    AbsoluteTime deadline;
    clock_interval_to_deadline(timeout, kMillisecondScale, reinterpret_cast<uint64_t *>(&deadline));

    IOLockLock(_hciLock);
    while (!m_interruptResp.completed) {
        int sleepRet = IOLockSleepDeadline(_hciLock, &m_interruptResp, deadline, THREAD_INTERRUPTIBLE);
        if (sleepRet != THREAD_AWAKENED) {
            IOLockUnlock(_hciLock);
            m_pInterruptReadPipe->abort(IOUSBHostIOSource::kAbortSynchronous);
            RTLog("%s timeout (%u ms)\n", __FUNCTION__, timeout);
            return kIOReturnTimeout;
        }
    }
    IOReturn ioStatus = m_interruptResp.status;
    uint32_t transferred = m_interruptResp.dataLen;
    IOLockUnlock(_hciLock);

    if (ioStatus != kIOReturnSuccess) {
        if (ioStatus == kIOReturnNotResponding || ioStatus == kIOUSBPipeStalled) {
            m_pInterruptReadPipe->clearStall(false);
        }
        RTLog("%s completion status: %s (0x%x), len=%u\n",
              __FUNCTION__, stringFromReturn(ioStatus), ioStatus, transferred);
        return ioStatus;
    }
    if (transferred == 0) {
        return kIOReturnError;
    }
    uint32_t copyLen = min(transferred, buf_size);
    if (buf) {
        memcpy(buf, mReadBuffer->getBytesNoCopy(), copyLen);
    }
    if (size) {
        *size = copyLen;
    }
    return kIOReturnSuccess;
}

IOReturn USBDeviceController::sendHCIRequest(HciCommandHdr *cmd, uint32_t timeout)
{
    uint32_t actualLength = 0;
    StandardUSB::DeviceRequest request = {
        .bmRequestType = makeDeviceRequestbmRequestType(kRequestDirectionOut, kRequestTypeClass, kRequestRecipientDevice),
        .bRequest = 0,
        .wValue = 0,
        .wIndex = 0,
        .wLength = (uint16_t)(HCI_COMMAND_HDR_SIZE + cmd->len)
    };
    return m_pInterface->deviceRequest(request, cmd, actualLength, timeout);
}

IOReturn USBDeviceController::bulkPipeRead(void *buf, uint32_t buf_size, uint32_t *size, uint32_t timeout)
{
    if (!m_pBulkReadPipe) {
        return kIOReturnNotOpen;
    }
    uint32_t actualLength = 0;
    IOReturn ret = m_pBulkReadPipe->io(mReadBuffer, (uint32_t)mReadBuffer->getLength(), actualLength, timeout);
    if (ret == kIOUSBPipeStalled) {
        m_pBulkReadPipe->clearStall(true);
        ret = m_pBulkReadPipe->io(mReadBuffer, (uint32_t)mReadBuffer->getLength(), actualLength, timeout);
    }
    if (ret == kIOReturnSuccess) {
        uint32_t copyLen = min(actualLength, buf_size);
        if (buf) {
            memcpy(buf, mReadBuffer->getBytesNoCopy(), copyLen);
        }
        if (size) {
            *size = copyLen;
        }
    }
    return ret;
}

IOReturn USBDeviceController::bulkWrite(const void *data, uint32_t length, uint32_t timeout)
{
    if (!m_pBulkWritePipe) {
        return kIOReturnNotOpen;
    }
    IOMemoryDescriptor *buffer = IOMemoryDescriptor::withAddress((void *)data, length, kIODirectionOut);
    if (!buffer) {
        return kIOReturnNoMemory;
    }
    IOReturn ret = buffer->prepare(kIODirectionOut);
    if (ret != kIOReturnSuccess) {
        buffer->release();
        return ret;
    }
    uint32_t actLen = 0;
    ret = m_pBulkWritePipe->io(buffer, (uint32_t)buffer->getLength(), actLen, timeout);
    buffer->complete(kIODirectionOut);
    buffer->release();
    return ret;
}

const char *USBDeviceController::stringFromReturn(IOReturn code)
{
    return m_pDevice ? m_pDevice->stringFromReturn(code) : "unknown";
}
