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
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

#include "RealtekBTPatcher.hpp"
#include "rtbtp_hci_rewrite.h"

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
// Classic BR/EDR Inquiry vs Create Connection arbitration on Monterey+ / Tahoe (disable with -rtbtclassicfixoff)
static bool enableClassicFix = true;
static IOSimpleLock *g_bundledOwnerLock = nullptr;
static IOSimpleLock *g_classicArbiterLock = nullptr;

void *CRealtekBTPatcher::_hookPipeInstance = nullptr;
bool CRealtekBTPatcher::_iosSourceCompletionRouted = false;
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
    if (g_bundledOwnerLock == nullptr)
        g_bundledOwnerLock = IOSimpleLockAlloc();
    if (g_classicArbiterLock == nullptr)
        g_classicArbiterLock = IOSimpleLockAlloc();
    PE_parse_boot_argn("rtbtidle", &idleTimeoutMs, sizeof(idleTimeoutMs));
    idleTimeoutMs = rtbtClampIdleMs(idleTimeoutMs);
    enableBleFix = checkKernelArgument("-rtbtlefix");
    enableClassicFix = !checkKernelArgument("-rtbtclassicfixoff");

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

static IOBufferMemoryDescriptor *writeHCIDescriptor = nullptr;
static IOBufferMemoryDescriptor *g_inquiryCancelDesc = nullptr;
static IOBufferMemoryDescriptor *g_readPageTimeoutDesc = nullptr;
static IOBufferMemoryDescriptor *g_clampedPageTimeoutDesc = nullptr;

static void releasePreparedDescriptor(IOBufferMemoryDescriptor *&desc)
{
    if (desc != nullptr) {
        desc->complete(kIODirectionInOut);
        OSSafeReleaseNULL(desc);
    }
}

void CRealtekBTPatcher::free()
{
    DBGLOG(DRV_NAME, "%s", __PRETTY_FUNCTION__);
    releasePreparedDescriptor(g_inquiryCancelDesc);
    releasePreparedDescriptor(g_readPageTimeoutDesc);
    releasePreparedDescriptor(g_clampedPageTimeoutDesc);
    if (writeHCIDescriptor != nullptr) {
        OSSafeReleaseNULL(writeHCIDescriptor);
    }
    if (g_bundledOwnerLock != nullptr) {
        IOSimpleLockFree(g_bundledOwnerLock);
        g_bundledOwnerLock = nullptr;
    }
    if (g_classicArbiterLock != nullptr) {
        IOSimpleLockFree(g_classicArbiterLock);
        g_classicArbiterLock = nullptr;
    }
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
            const bool hookInterruptPipe = enableBleFix || enableClassicFix;
            if (idleTimeoutMs || hookInterruptPipe) {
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

            if (hookInterruptPipe) {
                KernelPatcher::RouteRequest asyncIORequest {
                    "__ZN13IOUSBHostPipe2ioEP18IOMemoryDescriptorjP19IOUSBHostCompletionj",
                    newAsyncIO,
                    oldAsyncIO
                };
                patcher.routeMultiple(index, &asyncIORequest, 1, address, size);
                if (patcher.getError() != KernelPatcher::Error::NoError) {
                    patcher.clearError();
                }

                // macOS Tahoe: IOUSBHostPipe::io may tail-jump into one of the three
                // IOUSBHostIOSource::io overloads, so hook all of them.
                if (getKernelVersion() >= KernelVersion::Tahoe) {
                    KernelPatcher::RouteRequest iosourceIOCompletionRequest {
                        "__ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjP19IOUSBHostCompletionj",
                        newIOSourceIOCompletion,
                        oldIOSourceIOCompletion
                    };
                    patcher.routeMultiple(index, &iosourceIOCompletionRequest, 1, address, size);
                    if (patcher.getError() == KernelPatcher::Error::NoError) {
                        _iosSourceCompletionRouted = true;
                    } else {
                        patcher.clearError();
                    }

                    KernelPatcher::RouteRequest iosourceIORjjRequest {
                        "__ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjRjj",
                        newIOSourceIORjj,
                        oldIOSourceIORjj
                    };
                    patcher.routeMultiple(index, &iosourceIORjjRequest, 1, address, size);
                    if (patcher.getError() != KernelPatcher::Error::NoError) {
                        patcher.clearError();
                    }

                    KernelPatcher::RouteRequest iosourceIOBundledRequest {
                        "__ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjP26IOUSBHostBundledCompletionj",
                        newIOSourceIOBundled,
                        oldIOSourceIOBundled
                    };
                    patcher.routeMultiple(index, &iosourceIOBundledRequest, 1, address, size);
                    if (patcher.getError() != KernelPatcher::Error::NoError) {
                        patcher.clearError();
                    }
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

#define HCI_OP_INQUIRY                  0x0401
#define HCI_OP_INQUIRY_CANCEL           0x0402
#define HCI_OP_EXIT_PERIODIC_INQUIRY    0x0404
#define HCI_OP_CREATE_CONNECTION        0x0405
#define HCI_OP_CREATE_CONNECTION_CANCEL 0x0408
#define HCI_OP_REMOTE_NAME_REQ          0x0419
#define HCI_OP_REMOTE_NAME_REQ_CANCEL   0x041A
#define HCI_OP_RESET                    0x0c03
#define HCI_OP_READ_PAGE_TIMEOUT        0x0c17
#define HCI_OP_WRITE_PAGE_TIMEOUT       0x0c18
#define HCI_OP_LE_SET_SCAN_PARAM        0x200B
#define HCI_OP_LE_CREATE_CONNECTION     0x200D
#define HCI_OP_LE_CREATE_CONNECTION_CANCEL 0x200E
#define HCI_OP_LE_READ_REMOTE_FEATURES  0x2016
#define HCI_OP_LE_START_ENCRYPTION      0x2019
#define MAX_HCI_BUF_LEN                 255
#define HCI_EVT_INQUIRY_COMPLETE        0x01
#define HCI_EVT_CONNECTION_COMPLETE     0x03
#define HCI_EVT_REMOTE_NAME_REQ_COMPLETE 0x07
#define HCI_EVT_CMD_COMPLETE            0x0E
#define HCI_EVT_CMD_STATUS              0x0F
#define HCI_EVT_LE_META                 0x3E
#define HCI_EVT_LE_META_CONNECTION_COMPLETE 0x01
#define HCI_EVT_LE_META_ENHANCED_CONNECTION_COMPLETE 0x0A
#define HCI_EVT_LE_META_READ_REMOTE_FEATURES_COMPLETE 0x04

// Maximum Classic BR/EDR Page_Timeout slots allowed (0x2800 * 0.625 ms = 6400 ms) so an
// unanswered page finishes cleanly well inside bluetoothd's 30 s / 45 s watchdogs.
#define RTBT_MAX_PAGE_TIMEOUT_SLOTS     0x2800U
#define RTBT_DEFAULT_PAGE_TIMEOUT_MS    5120U

IOReturn CRealtekBTPatcher::newFindQueueRequest(void *that, unsigned short arg1, void *addr, unsigned short arg2, bool arg3, void **hciRequestPtr)
{
    IOReturn ret = FunctionCast(newFindQueueRequest, callbackRTBTPatcher->oldFindQueueRequest)(that, arg1, addr, arg2, arg3, hciRequestPtr);
    if (ret != 0 && arg1 == HCI_OP_LE_START_ENCRYPTION) {
        ret = FunctionCast(newFindQueueRequest, callbackRTBTPatcher->oldFindQueueRequest)(that, arg1, addr, 0xffff, arg3, hciRequestPtr);
    }
    return ret;
}

static StandardUSB::DeviceRequest randomAddressRequest;
static StandardUSB::DeviceRequest g_inquiryCancelReq;
static StandardUSB::DeviceRequest g_readPageTimeoutReq;
static StandardUSB::DeviceRequest g_clampedPageTimeoutReq;
static unsigned int g_subTransferredSink = 0;

static_assert((RTBTP_STATIC_RANDOM_ADDR_MSB & 0xC0U) == 0xC0U, "Static Random Address MSBs must be 11b");
static const uint8_t randomAddressHci[9] = { 0x05, 0x20, 0x06, 0x94, 0x50, 0x64, 0xD0, 0x78, RTBTP_STATIC_RANDOM_ADDR_MSB };
static const uint8_t inquiryCancelHci[3] = { 0x02, 0x04, 0x00 };
static const uint8_t readPageTimeoutHci[3] = { 0x17, 0x0C, 0x00 };
static const uint8_t clampedPageTimeoutHci[5] = {
    0x18, 0x0C, 0x02,
    (uint8_t)(RTBT_MAX_PAGE_TIMEOUT_SLOTS & 0xFF),
    (uint8_t)((RTBT_MAX_PAGE_TIMEOUT_SLOTS >> 8) & 0xFF)
};
static const uint8_t fakeInquiryCompleteEvent[3] = { HCI_EVT_INQUIRY_COMPLETE, 0x01, 0x00 };
static const uint8_t fakeInquiryBusyStatusEvent[6] = {
    HCI_EVT_CMD_STATUS, 0x04, 0x0C, 0x01,
    (uint8_t)(HCI_OP_INQUIRY & 0xFF),
    (uint8_t)((HCI_OP_INQUIRY >> 8) & 0xFF)
};

static int32_t remoteReadSCount = 0;
static int32_t g_leMetaStage = 0;

// Classic BR/EDR Inquiry (0x0401) vs Create Connection (0x0405) / Remote Name Request (0x0419)
// arbitration state (protected by g_classicArbiterLock):
//  1) Realtek controllers reject 0x0405 with 0x0C (Command Disallowed / STATUS 712) if 0x0401
//     is currently running; macOS does not cancel Inquiry before connecting when Bluetooth
//     Settings is open, so we inject 0x0402 (Inquiry Cancel) first and convert its 0x0E into
//     0x01 (Inquiry Complete).
//  2) Conversely, if macOS starts a new 0x0401 rescan ~250 ms after 0x0405 begins paging,
//     Realtek baseband firmware stalls the pending 0x0405 (45 s STATUS 621 timeout) and wedges
//     the peer BD_ADDR in 0x0B (CONNECTION_ALREADY_EXISTS / STATUS 711).  While Classic paging
//     is in flight, we substitute 0x0C17 (Read Page Timeout) and rewrite its 0x0E into a clean
//     0x0F (Command Status = 0x0C Command Disallowed) for 0x0401 so the controller is undisturbed.
static bool g_inquiryActive = false;
static uint64_t g_inquiryDeadlineMs = 0;
static bool g_classicConnectPending = false;
static uint64_t g_classicConnectDeadlineMs = 0;
static uint32_t g_injectedInquiryCancelPending = 0;
static uint64_t g_injectedInquiryCancelDeadlineMs = 0;
static uint32_t g_deferredInquiryRejectPending = 0;
static uint64_t g_deferredInquiryRejectDeadlineMs = 0;
static uint32_t g_pageTimeoutMs = RTBT_DEFAULT_PAGE_TIMEOUT_MS;

static IOBufferMemoryDescriptor *getPreparedCmdDescriptor(IOBufferMemoryDescriptor *&slot, const void *bytes, size_t len)
{
    if (slot == nullptr) {
        IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::withBytes(bytes, len, kIODirectionInOut);
        if (desc != nullptr) {
            if (desc->prepare(kIODirectionInOut) == kIOReturnSuccess) {
                slot = desc;
            } else {
                desc->release();
            }
        }
    }
    return slot;
}

static void resetClassicArbiterLocked()
{
    g_inquiryActive = false;
    g_inquiryDeadlineMs = 0;
    g_classicConnectPending = false;
    g_classicConnectDeadlineMs = 0;
    g_injectedInquiryCancelPending = 0;
    g_injectedInquiryCancelDeadlineMs = 0;
    g_deferredInquiryRejectPending = 0;
    g_deferredInquiryRejectDeadlineMs = 0;
    g_pageTimeoutMs = RTBT_DEFAULT_PAGE_TIMEOUT_MS;
}
// A synthetic LE Connection Complete (status 0x02) was appended after a successful
// LE Create Connection Cancel Command Complete.  A healthy controller also sends the
// real LE Connection Complete (status 0x02) a few ms later; suppress that duplicate.
// The flag stays armed for a short protection window so an immediate LE Create
// Connection (0x200D) from auto-reconnect does not clear it before the delayed
// hardware event arrives.  Cleared when the duplicate is consumed, when the window
// expires, or on HCI Reset.
static bool g_suppressDuplicateLeConnComplete = false;
static uint64_t g_suppressDuplicateLeConnCompleteDeadlineMs = 0;
static void resetLeGate(const char *why);

static uint64_t rtbtNowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}

// IOUSBHostFamily coalesces N completed bundled transfers into a single
// asyncBundledCompletion callback (ioCompletionCount = N) and only passes one owner
// pointer.  Reuse one refcounted AsyncOwnerData per original (owner, action) instead
// of allocating a fresh one for every enqueued I/O (which leaked N - 1 per bundle).
struct BundledOwnerSlot {
    AsyncOwnerData data;
    uint32_t pending;
};

static BundledOwnerSlot g_bundledOwnerSlots[8];
static AsyncOwnerData *acquireBundledOwner(IOUSBHostBundledCompletion *completion)
{
    if (completion == nullptr || completion->action == nullptr || g_bundledOwnerLock == nullptr)
        return nullptr;

    IOSimpleLockLock(g_bundledOwnerLock);
    BundledOwnerSlot *freeSlot = nullptr;
    for (size_t i = 0; i < arrsize(g_bundledOwnerSlots); i++) {
        BundledOwnerSlot *slot = &g_bundledOwnerSlots[i];
        if (slot->pending != 0 && slot->data.owner == completion->owner &&
            slot->data.bundledAction == completion->action) {
            slot->pending++;
            IOSimpleLockUnlock(g_bundledOwnerLock);
            return &slot->data;
        }
        if (slot->pending == 0 && freeSlot == nullptr)
            freeSlot = slot;
    }

    AsyncOwnerData *result = nullptr;
    if (freeSlot != nullptr) {
        freeSlot->data.owner = completion->owner;
        freeSlot->data.dataBuffer = nullptr;
        freeSlot->data.action = nullptr;
        freeSlot->data.bundledAction = completion->action;
        freeSlot->pending = 1;
        result = &freeSlot->data;
    }
    IOSimpleLockUnlock(g_bundledOwnerLock);
    return result;
}

static void releaseBundledOwner(AsyncOwnerData *owner, uint32_t completed)
{
    if (owner == nullptr || g_bundledOwnerLock == nullptr)
        return;

    IOSimpleLockLock(g_bundledOwnerLock);
    for (size_t i = 0; i < arrsize(g_bundledOwnerSlots); i++) {
        BundledOwnerSlot *slot = &g_bundledOwnerSlots[i];
        if (&slot->data == owner) {
            if (slot->pending > completed)
                slot->pending -= completed;
            else
                slot->pending = 0;
            if (slot->pending == 0) {
                slot->data.owner = nullptr;
                slot->data.bundledAction = nullptr;
            }
            break;
        }
    }
    IOSimpleLockUnlock(g_bundledOwnerLock);
}

IOReturn CRealtekBTPatcher::newHostDeviceRequest(void *that, IOService *provider, StandardUSB::DeviceRequest &request, void *data, IOMemoryDescriptor *descriptor, unsigned int &length, IOUSBHostCompletion *completion, unsigned int timeout)
{
    IOUSBHostDevice *dev = OSDynamicCast(IOUSBHostDevice, reinterpret_cast<OSObject *>(that));
    if (!isRealtekBTDevice(dev)) {
        return FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, data, descriptor, length, completion, timeout);
    }

    HciCommandHdr *hdr = nullptr;
    uint32_t availLen = 0;
    char hciBuf[MAX_HCI_BUF_LEN] = {0};

    // HCI commands arrive as Host-to-Device (OUT) USB class device requests with a data stage
    // of at least one HCI command header (request.wLength >= sizeof(HciCommandHdr)).
    // Note: `length` is IOUSBHostDevice::deviceRequest's `bytesTransferred` out-parameter (0 at entry).
    const bool isHciClassRequest = (request.bmRequestType & 0xE0) == 0x20;
    const uint16_t reqLen = USBToHost16(request.wLength);

    if (isHciClassRequest && data == nullptr && reqLen >= sizeof(HciCommandHdr)) {
        uint32_t readLen = 0;
        if (descriptor != nullptr &&
            (getKernelVersion() < KernelVersion::Sequoia || !descriptor->prepare(kIODirectionOut))) {
            if (descriptor->getLength() > 0) {
                readLen = (uint32_t)min(min(descriptor->getLength(), (IOByteCount)reqLen), (IOByteCount)MAX_HCI_BUF_LEN);
                descriptor->readBytes(0, hciBuf, readLen);
            }
            if (getKernelVersion() >= KernelVersion::Sequoia) {
                descriptor->complete(kIODirectionOut);
            }
        }
        if (readLen >= sizeof(HciCommandHdr)) {
            hdr = (HciCommandHdr *)hciBuf;
            availLen = readLen - (uint32_t)sizeof(HciCommandHdr);
        }

        if (hdr && hdr->opcode == HCI_OP_LE_SET_SCAN_PARAM && hdr->len >= 6 && availLen >= 6 && hdr->data[5] == 0x1) {
            if (!__atomic_load_n(&_randomAddressInit, __ATOMIC_ACQUIRE)) {
                randomAddressRequest = request;
                randomAddressRequest.wLength = HostToUSB16(9);
                unsigned int randLen = 9;
                if (writeHCIDescriptor == nullptr) {
                    writeHCIDescriptor = IOBufferMemoryDescriptor::withBytes(randomAddressHci, 9, kIODirectionInOut);
                }
                if (writeHCIDescriptor) {
                    writeHCIDescriptor->prepare(kIODirectionInOut);
                    FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, randomAddressRequest, nullptr, writeHCIDescriptor, randLen, nullptr, timeout);
                    writeHCIDescriptor->complete(kIODirectionInOut);
                    __atomic_store_n(&_randomAddressInit, true, __ATOMIC_RELEASE);
                }
            }
        }
    } else if (isHciClassRequest && data != nullptr && reqLen >= sizeof(HciCommandHdr)) {
        hdr = (HciCommandHdr *)data;
        availLen = (uint32_t)reqLen - (uint32_t)sizeof(HciCommandHdr);
    }

    if (hdr) {
        if (hdr->opcode == HCI_OP_LE_CREATE_CONNECTION) {
            // macOS starts the next LE connection attempt immediately after the
            // synthetic cancel-complete, before the controller's real trailing
            // LE Connection Complete(status 0x02) arrives.  Keep the suppression
            // flag alive across that immediate 0x200D; only drop it once the
            // short protection window has expired.
            if (__atomic_load_n(&g_suppressDuplicateLeConnComplete, __ATOMIC_ACQUIRE) &&
                rtbtNowMs() > __atomic_load_n(&g_suppressDuplicateLeConnCompleteDeadlineMs, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&g_suppressDuplicateLeConnComplete, false, __ATOMIC_RELEASE);
            }
            resetLeGate("LE Create Connection");
        } else if (hdr->opcode == HCI_OP_LE_CREATE_CONNECTION_CANCEL) {
            resetLeGate("LE Create Connection Cancel");
        } else if (hdr->opcode == HCI_OP_RESET) {
            __atomic_store_n(&_randomAddressInit, false, __ATOMIC_RELEASE);
            __atomic_store_n(&g_suppressDuplicateLeConnComplete, false, __ATOMIC_RELEASE);
            __atomic_store_n(&g_suppressDuplicateLeConnCompleteDeadlineMs, 0ULL, __ATOMIC_RELEASE);
            if (g_classicArbiterLock != nullptr) {
                IOSimpleLockLock(g_classicArbiterLock);
                resetClassicArbiterLocked();
                IOSimpleLockUnlock(g_classicArbiterLock);
            }
            resetLeGate("HCI Reset");
        }

        if (enableBleFix && hdr->opcode == HCI_OP_LE_READ_REMOTE_FEATURES) {
            // #514 single-event injection: arm the completion rewrite for the first real
            // LE Read Remote Features Complete (LE Meta 0x04). The fake LE Data Length
            // Change is appended to that same transfer, so do NOT resend 0x2016.
            __atomic_store_n(&remoteReadSCount, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_leMetaStage, 0, __ATOMIC_RELEASE);
        }

        if (enableClassicFix && g_classicArbiterLock != nullptr &&
            __atomic_load_n(&_hookPipeInstance, __ATOMIC_ACQUIRE) != nullptr) {
            const uint64_t now = rtbtNowMs();
            if (hdr->opcode == HCI_OP_WRITE_PAGE_TIMEOUT && hdr->len >= 2 && availLen >= 2) {
                uint16_t slots = (uint16_t)hdr->data[0] | ((uint16_t)hdr->data[1] << 8);
                bool clampSlots = false;
                if (slots > RTBT_MAX_PAGE_TIMEOUT_SLOTS) {
                    slots = (uint16_t)RTBT_MAX_PAGE_TIMEOUT_SLOTS;
                    clampSlots = true;
                }
                uint32_t timeoutMs = ((uint32_t)slots * 5U) / 8U;
                if (timeoutMs < 1000U)
                    timeoutMs = 1000U;
                IOSimpleLockLock(g_classicArbiterLock);
                g_pageTimeoutMs = timeoutMs;
                IOSimpleLockUnlock(g_classicArbiterLock);

                if (clampSlots) {
                    IOBufferMemoryDescriptor *clampDesc = getPreparedCmdDescriptor(
                        g_clampedPageTimeoutDesc, clampedPageTimeoutHci, sizeof(clampedPageTimeoutHci));
                    if (clampDesc != nullptr) {
                        g_clampedPageTimeoutReq = request;
                        g_clampedPageTimeoutReq.wLength = HostToUSB16(sizeof(clampedPageTimeoutHci));
                        g_subTransferredSink = 0;
                        DBGLOG(DRV_NAME, "clamped HCI_Write_Page_Timeout to %u slots (%u ms)", slots, timeoutMs);
                        IOReturn clampRet = FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(
                            that, provider, g_clampedPageTimeoutReq, nullptr, clampDesc, g_subTransferredSink, completion, timeout);
                        if (clampRet == kIOReturnSuccess && completion == nullptr)
                            length = reqLen;
                        return clampRet;
                    }
                }
            } else if (hdr->opcode == HCI_OP_INQUIRY) {
                bool deferInquiry = false;
                IOSimpleLockLock(g_classicArbiterLock);
                if (g_classicConnectPending && now <= g_classicConnectDeadlineMs) {
                    deferInquiry = true;
                    g_deferredInquiryRejectPending++;
                    g_deferredInquiryRejectDeadlineMs = now + 1000ULL;
                } else {
                    g_classicConnectPending = false;
                    uint32_t units = (hdr->len >= 4 && availLen >= 4 && hdr->data[3] > 0) ? (uint32_t)hdr->data[3] : 8U;
                    g_inquiryActive = true;
                    g_inquiryDeadlineMs = now + (uint64_t)units * 1280ULL + 500ULL;
                }
                IOSimpleLockUnlock(g_classicArbiterLock);

                if (deferInquiry) {
                    IOBufferMemoryDescriptor *subDesc = getPreparedCmdDescriptor(
                        g_readPageTimeoutDesc, readPageTimeoutHci, sizeof(readPageTimeoutHci));
                    if (subDesc != nullptr) {
                        g_readPageTimeoutReq = request;
                        g_readPageTimeoutReq.wLength = HostToUSB16(sizeof(readPageTimeoutHci));
                        g_subTransferredSink = 0;
                        DBGLOG(DRV_NAME, "shielding active Classic paging from concurrent HCI_Inquiry");
                        IOReturn subRet = FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(
                            that, provider, g_readPageTimeoutReq, nullptr, subDesc, g_subTransferredSink, completion, timeout);
                        if (subRet != kIOReturnSuccess) {
                            IOSimpleLockLock(g_classicArbiterLock);
                            if (g_deferredInquiryRejectPending > 0)
                                g_deferredInquiryRejectPending--;
                            IOSimpleLockUnlock(g_classicArbiterLock);
                        } else if (completion == nullptr) {
                            length = reqLen;
                        }
                        return subRet;
                    }
                    IOSimpleLockLock(g_classicArbiterLock);
                    if (g_deferredInquiryRejectPending > 0)
                        g_deferredInquiryRejectPending--;
                    IOSimpleLockUnlock(g_classicArbiterLock);
                }
            } else if (hdr->opcode == HCI_OP_INQUIRY_CANCEL || hdr->opcode == HCI_OP_EXIT_PERIODIC_INQUIRY) {
                IOSimpleLockLock(g_classicArbiterLock);
                g_inquiryActive = false;
                g_inquiryDeadlineMs = 0;
                IOSimpleLockUnlock(g_classicArbiterLock);
            } else if (hdr->opcode == HCI_OP_CREATE_CONNECTION || hdr->opcode == HCI_OP_REMOTE_NAME_REQ) {
                bool needInquiryCancel = false;
                IOSimpleLockLock(g_classicArbiterLock);
                if (g_inquiryActive && now <= g_inquiryDeadlineMs) {
                    needInquiryCancel = true;
                    g_inquiryActive = false;
                    g_inquiryDeadlineMs = 0;
                    g_injectedInquiryCancelPending++;
                    g_injectedInquiryCancelDeadlineMs = now + 1000ULL;
                } else {
                    g_inquiryActive = false;
                }
                g_classicConnectPending = true;
                g_classicConnectDeadlineMs = now + (uint64_t)g_pageTimeoutMs + 1500ULL;
                IOSimpleLockUnlock(g_classicArbiterLock);

                if (needInquiryCancel) {
                    IOBufferMemoryDescriptor *cancelDesc = getPreparedCmdDescriptor(
                        g_inquiryCancelDesc, inquiryCancelHci, sizeof(inquiryCancelHci));
                    if (cancelDesc != nullptr) {
                        g_inquiryCancelReq = request;
                        g_inquiryCancelReq.wLength = HostToUSB16(sizeof(inquiryCancelHci));
                        unsigned int cancelLen = (unsigned int)sizeof(inquiryCancelHci);
                        DBGLOG(DRV_NAME, "injecting HCI_Inquiry_Cancel prior to Classic paging opcode 0x%04x", hdr->opcode);
                        IOReturn cancelRet = FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(
                            that, provider, g_inquiryCancelReq, nullptr, cancelDesc, cancelLen, nullptr, timeout);
                        if (cancelRet != kIOReturnSuccess) {
                            IOSimpleLockLock(g_classicArbiterLock);
                            if (g_injectedInquiryCancelPending > 0)
                                g_injectedInquiryCancelPending--;
                            IOSimpleLockUnlock(g_classicArbiterLock);
                        }
                    } else {
                        IOSimpleLockLock(g_classicArbiterLock);
                        if (g_injectedInquiryCancelPending > 0)
                            g_injectedInquiryCancelPending--;
                        IOSimpleLockUnlock(g_classicArbiterLock);
                    }
                }
            }
        }
    }

    return FunctionCast(newHostDeviceRequest, callbackRTBTPatcher->oldHostDeviceRequest)(that, provider, request, data, descriptor, length, completion, timeout);
}

#define HCI_EVT_DISCONNECTION_COMPLETE     0x05

static void resetLeGate(const char *why)
{
    int32_t rr = __atomic_exchange_n(&remoteReadSCount, 0, __ATOMIC_ACQ_REL);
    int32_t stage = __atomic_exchange_n(&g_leMetaStage, 0, __ATOMIC_ACQ_REL);
    if (rr != 0 || stage != 0)
        DBGLOG(DRV_NAME, "[gate] reset remoteReadSCount=%d g_leMetaStage=%d (%s)",
               rr, stage, why ? why : "");
}

// Rewrites one HCI event transfer in place (single-event injection):
//  - on the FIRST real LE Read Remote Features Complete (LE Meta 0x04, Status == Success)
//    after LE Read Remote Features was issued (remoteReadSCount > 0) appends one 13-byte
//    LE Data Length Change event to the same transfer (handle from the real event);
//  - after a successful LE Create Connection Cancel Command Complete appends the missing
//    LE Connection Complete event (status 0x02), and suppresses the controller's own
//    trailing duplicate LE Connection Complete (status 0x02) if one arrives;
//  - resets LE gates and checks duplicate-cancel suppression on both LE Connection Complete
//    (0x01) and LE Enhanced Connection Complete (0x0A).
// Do NOT inject LE PHY Update Complete (0x0C) on macOS 26.7.3: it makes the RTL8821CE re-run
// PHY negotiation and soft-reset the whole Bluetooth stack.  Do NOT clear the LE Data Packet
// Length Extension bit in LE Read Local Supported Features: that would disable 251-byte PDUs
// on Bluetooth 5.x Realtek controllers; the single-event injection alone is sufficient.
static void rewriteHciEvent(IOMemoryDescriptor *dataBuffer, uint32_t &bytesTransferred)
{
    if (dataBuffer == nullptr || bytesTransferred < sizeof(HciEventHdr))
        return;

    const uint32_t origLen = bytesTransferred;
    const uint32_t extraLen = RTBTP_LE_DATA_LEN_EVT_LEN + RTBTP_LE_CANCEL_CC_EVT_LEN + 8U;
    if (origLen > UINT32_MAX - extraLen)
        return;

    const IOByteCount descLen = dataBuffer->getLength();
    if (descLen < (IOByteCount)origLen)
        return;

    uint32_t allocLen = origLen + extraLen;
    uint8_t stackBuf[320];
    bool usedHeap = allocLen > sizeof(stackBuf);
    void *buffer = usedHeap ? IOMalloc(allocLen) : stackBuf;
    if (buffer == nullptr)
        return;

    if (getKernelVersion() < KernelVersion::Sequoia || !dataBuffer->prepare(kIODirectionInOut)) {
        dataBuffer->readBytes(0, buffer, origLen);
        HciEventHdr *hdr = (HciEventHdr *)buffer;
        bool hdrComplete = ((uint32_t)hdr->len + sizeof(HciEventHdr)) <= origLen;

        if (enableClassicFix && g_classicArbiterLock != nullptr && hdrComplete) {
            const uint64_t now = rtbtNowMs();
            if (hdr->evt == HCI_EVT_INQUIRY_COMPLETE) {
                IOSimpleLockLock(g_classicArbiterLock);
                g_inquiryActive = false;
                g_inquiryDeadlineMs = 0;
                IOSimpleLockUnlock(g_classicArbiterLock);
            } else if (hdr->evt == HCI_EVT_CONNECTION_COMPLETE ||
                       hdr->evt == HCI_EVT_REMOTE_NAME_REQ_COMPLETE) {
                IOSimpleLockLock(g_classicArbiterLock);
                g_classicConnectPending = false;
                g_classicConnectDeadlineMs = 0;
                IOSimpleLockUnlock(g_classicArbiterLock);
            } else if (hdr->evt == HCI_EVT_CMD_STATUS && hdr->len >= 4) {
                const uint8_t cmdStatus = hdr->data[0];
                const uint16_t statusOp = (uint16_t)hdr->data[2] | ((uint16_t)hdr->data[3] << 8);
                if (cmdStatus != 0x00) {
                    IOSimpleLockLock(g_classicArbiterLock);
                    if (statusOp == HCI_OP_INQUIRY) {
                        g_inquiryActive = false;
                        g_inquiryDeadlineMs = 0;
                    } else if (statusOp == HCI_OP_CREATE_CONNECTION || statusOp == HCI_OP_REMOTE_NAME_REQ) {
                        g_classicConnectPending = false;
                        g_classicConnectDeadlineMs = 0;
                    }
                    IOSimpleLockUnlock(g_classicArbiterLock);
                }
            } else if (hdr->evt == HCI_EVT_CMD_COMPLETE && hdr->len >= 4) {
                const uint16_t cmdOp = (uint16_t)hdr->data[1] | ((uint16_t)hdr->data[2] << 8);
                if (cmdOp == HCI_OP_CREATE_CONNECTION_CANCEL || cmdOp == HCI_OP_REMOTE_NAME_REQ_CANCEL) {
                    IOSimpleLockLock(g_classicArbiterLock);
                    g_classicConnectPending = false;
                    g_classicConnectDeadlineMs = 0;
                    IOSimpleLockUnlock(g_classicArbiterLock);
                } else if (cmdOp == HCI_OP_INQUIRY_CANCEL) {
                    bool handleInjectedCancel = false;
                    IOSimpleLockLock(g_classicArbiterLock);
                    if (g_injectedInquiryCancelPending > 0) {
                        if (now <= g_injectedInquiryCancelDeadlineMs) {
                            g_injectedInquiryCancelPending--;
                            handleInjectedCancel = true;
                        } else {
                            g_injectedInquiryCancelPending = 0;
                        }
                    }
                    IOSimpleLockUnlock(g_classicArbiterLock);

                    if (handleInjectedCancel) {
                        if (hdr->data[3] == 0x00 && origLen >= sizeof(fakeInquiryCompleteEvent)) {
                            // Controller stopped an active Inquiry and will not emit Inquiry Complete;
                            // synthesize Inquiry Complete (0x01) so bluetoothd finishes its scan cleanly.
                            memcpy(buffer, fakeInquiryCompleteEvent, sizeof(fakeInquiryCompleteEvent));
                            dataBuffer->writeBytes(0, buffer, sizeof(fakeInquiryCompleteEvent));
                            bytesTransferred = (uint32_t)sizeof(fakeInquiryCompleteEvent);
                        } else {
                            // Inquiry had already completed naturally; drop our orphan 0x0402 response.
                            bytesTransferred = 0;
                        }
                        if (getKernelVersion() >= KernelVersion::Sequoia)
                            dataBuffer->complete(kIODirectionInOut);
                        if (usedHeap)
                            IOFree(buffer, allocLen);
                        return;
                    }
                } else if (cmdOp == HCI_OP_READ_PAGE_TIMEOUT) {
                    bool handleDeferredInquiry = false;
                    IOSimpleLockLock(g_classicArbiterLock);
                    if (g_deferredInquiryRejectPending > 0) {
                        if (now <= g_deferredInquiryRejectDeadlineMs) {
                            g_deferredInquiryRejectPending--;
                            handleDeferredInquiry = true;
                        } else {
                            g_deferredInquiryRejectPending = 0;
                        }
                    }
                    IOSimpleLockUnlock(g_classicArbiterLock);

                    if (handleDeferredInquiry && origLen >= sizeof(fakeInquiryBusyStatusEvent)) {
                        memcpy(buffer, fakeInquiryBusyStatusEvent, sizeof(fakeInquiryBusyStatusEvent));
                        dataBuffer->writeBytes(0, buffer, sizeof(fakeInquiryBusyStatusEvent));
                        bytesTransferred = (uint32_t)sizeof(fakeInquiryBusyStatusEvent);
                        if (getKernelVersion() >= KernelVersion::Sequoia)
                            dataBuffer->complete(kIODirectionInOut);
                        if (usedHeap)
                            IOFree(buffer, allocLen);
                        return;
                    }
                }
            }
        }

        const uint32_t maxWriteCap = (descLen < (IOByteCount)allocLen) ? (uint32_t)descLen : allocLen;
        uint32_t outLen = origLen;
        RtbtHciAction action = rtbtProcessLeHciEvent(
            static_cast<uint8_t *>(buffer),
            origLen,
            maxWriteCap,
            rtbtNowMs(),
            enableBleFix,
            &remoteReadSCount,
            &g_leMetaStage,
            &g_suppressDuplicateLeConnComplete,
            &g_suppressDuplicateLeConnCompleteDeadlineMs,
            &outLen);
        if (action == RtbtHciAction::Drop) {
            bytesTransferred = 0;
            DBGLOG(DRV_NAME, "suppressed duplicate LE Connection Complete (status 0x02)");
        } else if (action == RtbtHciAction::Rewrite) {
            dataBuffer->writeBytes(0, buffer, outLen);
            bytesTransferred = outLen;
        }

        if (getKernelVersion() >= KernelVersion::Sequoia)
            dataBuffer->complete(kIODirectionInOut);
    }
    if (usedHeap)
        IOFree(buffer, allocLen);
}

static void asyncIOCompletion(void *owner, void *parameter, IOReturn status, uint32_t bytesTransferred)
{
    AsyncOwnerData *asyncOwner = (AsyncOwnerData *)owner;
    if (status == kIOReturnSuccess)
        rewriteHciEvent(asyncOwner->dataBuffer, bytesTransferred);
    if (asyncOwner->action) {
        asyncOwner->action(asyncOwner->owner, parameter, status, bytesTransferred);
    }
    delete asyncOwner;
}

static void asyncBundledCompletion(void *owner, uint32_t ioCompletionCount, IOMemoryDescriptor **dataBufferArray,
                                   void **parameter, IOReturn *statusArray, uint32_t *actualByteCountArray)
{
    AsyncOwnerData *asyncOwner = (AsyncOwnerData *)owner;
    if (asyncOwner == nullptr)
        return;

    if (dataBufferArray != nullptr && statusArray != nullptr && actualByteCountArray != nullptr) {
        for (uint32_t i = 0; i < ioCompletionCount; i++) {
            if (statusArray[i] != kIOReturnSuccess)
                continue;
            uint32_t bytesTransferred = actualByteCountArray[i];
            rewriteHciEvent(dataBufferArray[i], bytesTransferred);
            actualByteCountArray[i] = bytesTransferred;
        }
    }
    if (asyncOwner->bundledAction != nullptr) {
        asyncOwner->bundledAction(asyncOwner->owner, ioCompletionCount, dataBufferArray, parameter, statusArray, actualByteCountArray);
    }
    releaseBundledOwner(asyncOwner, ioCompletionCount);
}

static bool isHookedIOSource(void *that)
{
    return that != nullptr && that == __atomic_load_n(&CRealtekBTPatcher::_hookPipeInstance, __ATOMIC_ACQUIRE);
}

IOReturn CRealtekBTPatcher::newAsyncIO(void *that, IOMemoryDescriptor *dataBuffer, uint32_t bytesTransferred, IOUSBHostCompletion *completion, uint32_t completionTimeoutMs)
{
    // On Tahoe, IOUSBHostPipe::io tail-jumps into IOUSBHostIOSource::io, which is hooked below.
    // Wrapping here as well would wrap the same completion twice, so only do it when the
    // IOSource::io(Completion) route is absent.
    if ((enableBleFix || enableClassicFix) && !_iosSourceCompletionRouted && isHookedIOSource(that) && completion) {
        AsyncOwnerData *ownerData = new AsyncOwnerData;
        ownerData->action = completion->action;
        ownerData->bundledAction = nullptr;
        ownerData->owner = completion->owner;
        ownerData->dataBuffer = dataBuffer;
        IOUSBHostCompletion wrappedCompletion = *completion;
        wrappedCompletion.owner = ownerData;
        wrappedCompletion.action = asyncIOCompletion;
        IOReturn ret = FunctionCast(newAsyncIO, callbackRTBTPatcher->oldAsyncIO)(that, dataBuffer, bytesTransferred, &wrappedCompletion, completionTimeoutMs);
        if (ret != kIOReturnSuccess)
            delete ownerData;
        return ret;
    }
    return FunctionCast(newAsyncIO, callbackRTBTPatcher->oldAsyncIO)(that, dataBuffer, bytesTransferred, completion, completionTimeoutMs);
}

IOReturn CRealtekBTPatcher::newIOSourceIOCompletion(void *that, IOMemoryDescriptor *dataBuffer, uint32_t dataBufferLength, IOUSBHostCompletion *completion, uint32_t completionTimeoutMs)
{
    if ((enableBleFix || enableClassicFix) && isHookedIOSource(that) && completion) {
        AsyncOwnerData *ownerData = new AsyncOwnerData;
        ownerData->action = completion->action;
        ownerData->bundledAction = nullptr;
        ownerData->owner = completion->owner;
        ownerData->dataBuffer = dataBuffer;
        IOUSBHostCompletion wrappedCompletion = *completion;
        wrappedCompletion.owner = ownerData;
        wrappedCompletion.action = asyncIOCompletion;
        IOReturn ret = FunctionCast(newIOSourceIOCompletion, callbackRTBTPatcher->oldIOSourceIOCompletion)(that, dataBuffer, dataBufferLength, &wrappedCompletion, completionTimeoutMs);
        if (ret != kIOReturnSuccess)
            delete ownerData;
        return ret;
    }
    return FunctionCast(newIOSourceIOCompletion, callbackRTBTPatcher->oldIOSourceIOCompletion)(that, dataBuffer, dataBufferLength, completion, completionTimeoutMs);
}

IOReturn CRealtekBTPatcher::newIOSourceIORjj(void *that, IOMemoryDescriptor *dataBuffer, uint32_t dataBufferLength, uint32_t &bytesTransferred, uint32_t completionTimeoutMs)
{
    IOReturn ret = FunctionCast(newIOSourceIORjj, callbackRTBTPatcher->oldIOSourceIORjj)(that, dataBuffer, dataBufferLength, bytesTransferred, completionTimeoutMs);
    if ((enableBleFix || enableClassicFix) && ret == kIOReturnSuccess && isHookedIOSource(that))
        rewriteHciEvent(dataBuffer, bytesTransferred);
    return ret;
}

IOReturn CRealtekBTPatcher::newIOSourceIOBundled(void *that, IOMemoryDescriptor *dataBuffer, uint32_t dataBufferLength, IOUSBHostBundledCompletion *completion, uint32_t completionTimeoutMs)
{
    if ((enableBleFix || enableClassicFix) && isHookedIOSource(that) && completion) {
        AsyncOwnerData *ownerData = acquireBundledOwner(completion);
        if (ownerData != nullptr) {
            IOUSBHostBundledCompletion wrappedCompletion = *completion;
            wrappedCompletion.owner = ownerData;
            wrappedCompletion.action = asyncBundledCompletion;
            IOReturn ret = FunctionCast(newIOSourceIOBundled, callbackRTBTPatcher->oldIOSourceIOBundled)(that, dataBuffer, dataBufferLength, &wrappedCompletion, completionTimeoutMs);
            if (ret != kIOReturnSuccess)
                releaseBundledOwner(ownerData, 1);
            return ret;
        }
    }
    return FunctionCast(newIOSourceIOBundled, callbackRTBTPatcher->oldIOSourceIOBundled)(that, dataBuffer, dataBufferLength, completion, completionTimeoutMs);
}

void CRealtekBTPatcher::captureRealtekInterruptPipe(void *that, StandardUSB::EndpointDescriptor const *descriptor, IOUSBHostDevice *device)
{
    if (!isRealtekBTDevice(device) || !descriptor) {
        return;
    }
    if (rtbtIsInterruptInEndpoint(StandardUSB::getEndpointAddress(descriptor),
                                  StandardUSB::getEndpointType(descriptor),
                                  kIOUSBEndpointTypeInterrupt)) {
        __atomic_store_n(&CRealtekBTPatcher::_hookPipeInstance, that, __ATOMIC_RELEASE);
    }
}

static bool isPrimaryBluetoothInterface(IOUSBHostInterface *interface)
{
    if (!interface) {
        return false;
    }
    const StandardUSB::InterfaceDescriptor *ifDesc = interface->getInterfaceDescriptor();
    return ifDesc != nullptr && ifDesc->bInterfaceClass == 0xE0 && ifDesc->bInterfaceNumber == 0;
}

int CRealtekBTPatcher::newInitPipe(void *that, StandardUSB::EndpointDescriptor const *descriptor, StandardUSB::SuperSpeedEndpointCompanionDescriptor const *superDescriptor, AppleUSBHostController *controller, IOUSBHostDevice *device, IOUSBHostInterface *interface, unsigned char a7, unsigned short a8)
{
    int ret = FunctionCast(newInitPipe, callbackRTBTPatcher->oldInitPipe)(that, descriptor, superDescriptor, controller, device, interface, a7, a8);
    if (isPrimaryBluetoothInterface(interface)) {
        captureRealtekInterruptPipe(that, descriptor, device);
    }
    return ret;
}

int CRealtekBTPatcher::newInitPipeConfig(void *that, StandardUSB::EndpointDescriptor const *descriptor, StandardUSB::ConfigurationDescriptor const *configDescriptor, AppleUSBHostController *controller, IOUSBHostDevice *device, IOUSBHostInterface *interface, unsigned char a7, unsigned short a8)
{
    int ret = FunctionCast(newInitPipeConfig, callbackRTBTPatcher->oldInitPipeConfig)(that, descriptor, configDescriptor, controller, device, interface, a7, a8);
    if (isPrimaryBluetoothInterface(interface)) {
        captureRealtekInterruptPipe(that, descriptor, device);
    }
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

    if ((enableBleFix || enableClassicFix) && ifDesc->bInterfaceNumber == 0 && (address & 0x80) != 0) {
        const StandardUSB::ConfigurationDescriptor *cfgDesc = interface->getConfigurationDescriptor();
        if (cfgDesc) {
            const StandardUSB::EndpointDescriptor *epDesc = nullptr;
            while ((epDesc = StandardUSB::getNextEndpointDescriptor(cfgDesc, ifDesc, epDesc)) != nullptr) {
                if (StandardUSB::getEndpointAddress(epDesc) == address &&
                    rtbtIsInterruptInEndpoint(address, StandardUSB::getEndpointType(epDesc), kIOUSBEndpointTypeInterrupt)) {
                    __atomic_store_n(&CRealtekBTPatcher::_hookPipeInstance, pipe, __ATOMIC_RELEASE);
                    break;
                }
            }
        }
    }

    if (!idleTimeoutMs) {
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
