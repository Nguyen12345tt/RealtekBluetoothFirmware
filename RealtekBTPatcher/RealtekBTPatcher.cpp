//
//  RealtekBTPatcher.cpp
//  RealtekBTPatcher
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBTPatcher / IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#define __ACIDANTHERA_MAC_SDK 2600
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

#include "RealtekBTPatcher.hpp"

static CRealtekBTPatcher rtbtPatcher;
static CRealtekBTPatcher *callbackRTBTPatcher = nullptr;

static const char *bootargOff[] {
    "-rtbtcompatoff"
};

static const char *bootargDebug[] {
    "-rtbtcompatdbg"
};

static const char *bootargBeta[] {
    "-rtbtcompatbeta"
};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::MountainLion,
    KernelVersion::Tahoe,
    []() {
        rtbtPatcher.init();
    }
};

static const char *RealtekBTPatcher_IOBluetoothFamily[] {
    "/System/Library/Extensions/IOBluetoothFamily.kext/Contents/MacOS/IOBluetoothFamily"
};

static KernelPatcher::KextInfo RealtekBTPatcher_IOBluetoothInfo {
    "com.apple.iokit.IOBluetoothFamily",
    RealtekBTPatcher_IOBluetoothFamily,
    1,
    {true, true},
    {},
    KernelPatcher::KextInfo::Unloaded
};

static const char *RealtekBTPatcher_IOUSBHostFamily[] {
    "/System/Library/Extensions/IOUSBHostFamily.kext/Contents/MacOS/IOUSBHostFamily"
};

static KernelPatcher::KextInfo RealtekBTPatcher_IOUsbHostInfo {
    "com.apple.iokit.IOUSBHostFamily",
    RealtekBTPatcher_IOUSBHostFamily,
    1,
    {true, true},
    {},
    KernelPatcher::KextInfo::Unloaded
};

// USB idle suspend timeout in ms (default 2000 ms; pass rtbtidle=0 to disable)
static uint32_t idleTimeoutMs = 2000;
// Optional BLE workarounds on Monterey+ / Tahoe (enable with -rtbtlefix)
static bool enableBleFix = false;

void *CRealtekBTPatcher::_hookPipeInstance = nullptr;
bool CRealtekBTPatcher::_randomAddressInit = false;

bool CRealtekBTPatcher::isRealtekBTDevice(IOUSBHostDevice *device)
{
    if (!device) {
        return false;
    }
    OSBoolean *loaded = OSDynamicCast(OSBoolean, device->getProperty("RealtekFirmwareLoaded"));
    return (loaded && loaded->isTrue());
}

bool CRealtekBTPatcher::init()
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
    callbackRTBTPatcher = this;
    PE_parse_boot_argn("rtbtidle", &idleTimeoutMs, sizeof(idleTimeoutMs));
    enableBleFix = checkKernelArgument("-rtbtlefix");

    if (getKernelVersion() < KernelVersion::Monterey) {
        lilu.onKextLoadForce(&RealtekBTPatcher_IOBluetoothInfo, 1,
        [](void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
            (void)user;
            callbackRTBTPatcher->processKext(patcher, index, address, size);
        }, this);
    } else {
        lilu.onKextLoadForce(&RealtekBTPatcher_IOUsbHostInfo, 1,
        [](void *user, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
            (void)user;
            callbackRTBTPatcher->processKext(patcher, index, address, size);
        }, this);
    }
    return true;
}

void CRealtekBTPatcher::free()
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
}

void CRealtekBTPatcher::processKext(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size)
{
    if (getKernelVersion() < KernelVersion::Monterey) {
        if (RealtekBTPatcher_IOBluetoothInfo.loadIndex == index) {
            KernelPatcher::RouteRequest findQueueRequestRequest {
                "__ZN25IOBluetoothHostController17FindQueuedRequestEtP22BluetoothDeviceAddresstbPP21IOBluetoothHCIRequest",
                newFindQueueRequest,
                oldFindQueueRequest
            };
            patcher.routeMultiple(index, &findQueueRequestRequest, 1, address, size);
            if (patcher.getError() != KernelPatcher::Error::NoError) {
                SYSLOG(DRV_NAME, "failed to resolve %s, error = %d", findQueueRequestRequest.symbol, patcher.getError());
                patcher.clearError();
            }
        }
    } else {
        if (RealtekBTPatcher_IOUsbHostInfo.loadIndex == index) {
            if (idleTimeoutMs) {
                KernelPatcher::RouteRequest copyPipeRequest {
                    "__ZN18IOUSBHostInterface8copyPipeEh",
                    newCopyPipe,
                    oldCopyPipe
                };
                patcher.routeMultiple(index, &copyPipeRequest, 1, address, size);
                if (patcher.getError() != KernelPatcher::Error::NoError) {
                    patcher.clearError();
                }
            }

            KernelPatcher::RouteRequest hostDeviceRequest {
                "__ZN15IOUSBHostDevice13deviceRequestEP9IOServiceRN11StandardUSB13DeviceRequestEPvP18IOMemoryDescriptorRjP19IOUSBHostCompletionj",
                newHostDeviceRequest,
                oldHostDeviceRequest
            };
            patcher.routeMultiple(index, &hostDeviceRequest, 1, address, size);
            if (patcher.getError() != KernelPatcher::Error::NoError) {
                patcher.clearError();
            }

            if (enableBleFix) {
                KernelPatcher::RouteRequest asyncIORequest {
                    "__ZN13IOUSBHostPipe2ioEP18IOMemoryDescriptorjP19IOUSBHostCompletionj",
                    newAsyncIO,
                    oldAsyncIO
                };
                patcher.routeMultiple(index, &asyncIORequest, 1, address, size);
                if (patcher.getError() != KernelPatcher::Error::NoError) {
                    patcher.clearError();
                }

                KernelPatcher::RouteRequest initPipeConfigRequest {
                    "__ZN13IOUSBHostPipe28initWithDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_23ConfigurationDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht",
                    newInitPipeConfig,
                    oldInitPipeConfig
                };
                patcher.routeMultiple(index, &initPipeConfigRequest, 1, address, size);
                if (patcher.getError() != KernelPatcher::Error::NoError) {
                    patcher.clearError();
                }

                KernelPatcher::RouteRequest initPipeRequest {
                    "__ZN13IOUSBHostPipe28initWithDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_37SuperSpeedEndpointCompanionDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht",
                    newInitPipe,
                    oldInitPipe
                };
                patcher.routeMultiple(index, &initPipeRequest, 1, address, size);
                if (patcher.getError() != KernelPatcher::Error::NoError) {
                    patcher.clearError();
                }
            }
        }
    }
}

#define HCI_OP_LE_START_ENCRYPTION      0x2019
#define MAX_HCI_BUF_LEN                 255
#define HCI_OP_RESET                    0x0c03
#define HCI_OP_LE_SET_SCAN_PARAM        0x200B
#define HCI_OP_LE_READ_REMOTE_FEATURES  0x2016
#define HCI_EVT_LE_META                 0x3E
#define HCI_EVT_LE_META_READ_REMOTE_FEATURES_COMPLETE 0x04

IOReturn CRealtekBTPatcher::newFindQueueRequest(void *that, unsigned short arg1, void *addr, unsigned short arg2, bool arg3, void **hciRequestPtr)
{
    IOReturn ret = FunctionCast(newFindQueueRequest, callbackRTBTPatcher->oldFindQueueRequest)(that, arg1, addr, arg2, arg3, hciRequestPtr);
    if (ret != 0 && arg1 == HCI_OP_LE_START_ENCRYPTION) {
        ret = FunctionCast(newFindQueueRequest, callbackRTBTPatcher->oldFindQueueRequest)(that, arg1, addr, 0xffff, arg3, hciRequestPtr);
    }
    return ret;
}

static StandardUSB::DeviceRequest randomAddressRequest;
static const uint8_t randomAddressHci[9] = { 0x05, 0x20, 0x06, 0x94, 0x50, 0x64, 0xD0, 0x78, 0x6B };
static IOBufferMemoryDescriptor *writeHCIDescriptor = nullptr;
static int remoteReadSCount = 0;

IOReturn CRealtekBTPatcher::newHostDeviceRequest(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data, IOMemoryDescriptor *descriptor, unsigned int &length, IOUSBHostCompletion *completion, unsigned int timeout)
{
    IOUSBHostDevice *dev = OSDynamicCast(IOUSBHostDevice, reinterpret_cast<OSObject *>(that));
    if (!isRealtekBTDevice(dev)) {
        return FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, data, descriptor, length, completion, timeout);
    }

    HciCommandHdr *hdr = nullptr;
    char hciBuf[MAX_HCI_BUF_LEN] = {0};

    if (data == nullptr) {
        if (descriptor != nullptr &&
            (getKernelVersion() < KernelVersion::Sequoia || !descriptor->prepare(kIODirectionOut))) {
            if (descriptor->getLength() > 0) {
                descriptor->readBytes(0, hciBuf, min(descriptor->getLength(), (IOByteCount)MAX_HCI_BUF_LEN));
            }
            if (getKernelVersion() >= KernelVersion::Sequoia) {
                descriptor->complete(kIODirectionOut);
            }
        }
        hdr = (HciCommandHdr *)hciBuf;
        if (hdr->opcode == HCI_OP_LE_SET_SCAN_PARAM && hdr->len >= 6 && hdr->data[5] == 0x1) {
            if (!_randomAddressInit) {
                randomAddressRequest = request;
                randomAddressRequest.wLength = 9;
                unsigned int randLen = 9;
                if (writeHCIDescriptor == nullptr) {
                    writeHCIDescriptor = IOBufferMemoryDescriptor::withBytes(randomAddressHci, 9, kIODirectionInOut);
                }
                if (writeHCIDescriptor) {
                    writeHCIDescriptor->prepare(kIODirectionInOut);
                    FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, randomAddressRequest, nullptr, writeHCIDescriptor, randLen, nullptr, timeout);
                    writeHCIDescriptor->complete(kIODirectionInOut);
                }
                _randomAddressInit = true;
            }
        } else if (enableBleFix && hdr->opcode == HCI_OP_LE_READ_REMOTE_FEATURES) {
            remoteReadSCount += 2;
            FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, nullptr, descriptor, length, nullptr, timeout);
            FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, nullptr, descriptor, length, nullptr, timeout);
        }
    } else {
        hdr = (HciCommandHdr *)data;
    }

    if (hdr && hdr->opcode == HCI_OP_RESET) {
        _randomAddressInit = false;
    }

    return FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, data, descriptor, length, completion, timeout);
}

static uint8_t fakePhyUpdateCompleteEvent[8]   = { 0x3E, 0x06, 0x0C, 0x00, 0x00, 0x00, 0x02, 0x02 };
static uint8_t fakeDataLengthChangeEvent[13]   = { 0x3E, 0x0B, 0x07, 0x00, 0x00, 0x1B, 0x00, 0x48, 0x01, 0x1B, 0x00, 0x48, 0x01 };

static void asyncIOCompletion(void *owner, void *parameter, IOReturn status, uint32_t bytesTransferred)
{
    AsyncOwnerData *asyncOwner = (AsyncOwnerData *)owner;
    IOMemoryDescriptor *dataBuffer = asyncOwner->dataBuffer;
    static int leMetaStage = 0;
    uint32_t allocLen = bytesTransferred;

    if (dataBuffer && bytesTransferred) {
        void *buffer = IOMalloc(allocLen);
        if (buffer) {
            if (dataBuffer->getLength() > 0 && (getKernelVersion() < KernelVersion::Sequoia || !dataBuffer->prepare(kIODirectionInOut))) {
                dataBuffer->readBytes(0, buffer, allocLen);
                HciEventHdr *hdr = (HciEventHdr *)buffer;
                if (hdr->evt == HCI_EVT_LE_META && hdr->data[0] == HCI_EVT_LE_META_READ_REMOTE_FEATURES_COMPLETE) {
                    if (leMetaStage == 0) {
                        leMetaStage = 1;
                    } else if (leMetaStage == 1) {
                        fakePhyUpdateCompleteEvent[4] = hdr->data[2];
                        fakePhyUpdateCompleteEvent[5] = hdr->data[3];
                        dataBuffer->writeBytes(0, fakePhyUpdateCompleteEvent, 8);
                        bytesTransferred = 8;
                        leMetaStage = 2;
                        remoteReadSCount--;
                    } else {
                        fakeDataLengthChangeEvent[3] = hdr->data[2];
                        fakeDataLengthChangeEvent[4] = hdr->data[3];
                        dataBuffer->writeBytes(0, fakeDataLengthChangeEvent, 13);
                        bytesTransferred = 13;
                        leMetaStage = 0;
                        remoteReadSCount--;
                    }
                }
                if (getKernelVersion() >= KernelVersion::Sequoia) {
                    dataBuffer->complete(kIODirectionInOut);
                }
            }
            IOFree(buffer, allocLen);
        }
    }
    if (asyncOwner->action) {
        asyncOwner->action(asyncOwner->owner, parameter, status, bytesTransferred);
    }
    delete asyncOwner;
}

IOReturn CRealtekBTPatcher::newAsyncIO(void *that, IOMemoryDescriptor *dataBuffer, uint32_t bytesTransferred, IOUSBHostCompletion *completion, uint32_t completionTimeoutMs)
{
    if (remoteReadSCount > 0 && that == _hookPipeInstance && completion) {
        AsyncOwnerData *ownerData = new AsyncOwnerData;
        ownerData->action = completion->action;
        ownerData->owner = completion->owner;
        ownerData->dataBuffer = dataBuffer;
        completion->action = asyncIOCompletion;
        completion->owner = ownerData;
    }
    return FunctionCast(newAsyncIO, callbackRTBTPatcher->oldAsyncIO)(that, dataBuffer, bytesTransferred, completion, completionTimeoutMs);
}

void CRealtekBTPatcher::captureRealtekInterruptPipe(void *that, StandardUSB::EndpointDescriptor const *descriptor, IOUSBHostDevice *device)
{
    if (!isRealtekBTDevice(device) || !descriptor) {
        return;
    }
    uint8_t epType = StandardUSB::getEndpointType(descriptor);
    if (epType == kIOUSBEndpointTypeInterrupt) {
        CRealtekBTPatcher::_hookPipeInstance = that;
    }
}

int CRealtekBTPatcher::newInitPipe(void *that, StandardUSB::EndpointDescriptor const *descriptor, StandardUSB::SuperSpeedEndpointCompanionDescriptor const *superDescriptor, AppleUSBHostController *controller, IOUSBHostDevice *device, IOUSBHostInterface *interface, unsigned char a7, unsigned short a8)
{
    int ret = FunctionCast(newInitPipe, callbackRTBTPatcher->oldInitPipe)(that, descriptor, superDescriptor, controller, device, interface, a7, a8);
    captureRealtekInterruptPipe(that, descriptor, device);
    return ret;
}

int CRealtekBTPatcher::newInitPipeConfig(void *that, StandardUSB::EndpointDescriptor const *descriptor, StandardUSB::ConfigurationDescriptor const *configDescriptor, AppleUSBHostController *controller, IOUSBHostDevice *device, IOUSBHostInterface *interface, unsigned char a7, unsigned short a8)
{
    int ret = FunctionCast(newInitPipeConfig, callbackRTBTPatcher->oldInitPipeConfig)(that, descriptor, configDescriptor, controller, device, interface, a7, a8);
    captureRealtekInterruptPipe(that, descriptor, device);
    return ret;
}

void *CRealtekBTPatcher::newCopyPipe(void *that, uint8_t address)
{
    void *pipe = FunctionCast(newCopyPipe, callbackRTBTPatcher->oldCopyPipe)(that, address);
    if (pipe) {
        enableIdlePolicy(static_cast<IOService *>(that), pipe, address);
    }
    return pipe;
}

void CRealtekBTPatcher::enableIdlePolicy(IOService *service, void *pipe, uint8_t address)
{
    IOUSBHostInterface *interface = OSDynamicCast(IOUSBHostInterface, service);
    IOUSBHostDevice *device = interface ? OSDynamicCast(IOUSBHostDevice, interface->getProvider()) : nullptr;
    if (!isRealtekBTDevice(device)) {
        return;
    }

    const StandardUSB::InterfaceDescriptor *ifDesc = interface->getInterfaceDescriptor();
    if (!ifDesc || ifDesc->bInterfaceClass != 0xE0) {
        return;
    }

    IOReturn interfaceRet = interface->IOUSBHostInterface::setIdlePolicy(idleTimeoutMs);
    IOReturn pipeRet = kIOReturnSuccess;
    if ((address & 0x80) != 0 && ifDesc->bInterfaceNumber == 0) {
        pipeRet = static_cast<IOUSBHostPipe *>(pipe)->IOUSBHostPipe::setIdlePolicy(idleTimeoutMs);
    }
    DBGLOG(DRV_NAME, "idle policy %u ms: interface %u (0x%x), pipe 0x%02x (0x%x)",
           idleTimeoutMs, ifDesc->bInterfaceNumber, interfaceRet, address, pipeRet);
    if (interfaceRet == kIOReturnSuccess && pipeRet == kIOReturnSuccess) {
        interface->setProperty("IdlePolicyMs", idleTimeoutMs, 32);
    }
}
