#ifndef rtbtp_hci_rewrite_h
#define rtbtp_hci_rewrite_h

#include <stdint.h>
#include <string.h>

// Bluetooth Core Spec Vol 6 Part B section 1.3.2:
// Static Random Address MSB must have top two bits set to 11b (0xEB, not 0x6B).
#define RTBTP_STATIC_RANDOM_ADDR_MSB 0xEBU

static constexpr uint32_t RTBTP_MIN_IDLE_MS = 250U;
static constexpr uint32_t RTBTP_MAX_IDLE_MS = 60000U;
static constexpr uint32_t RTBTP_LE_DATA_LEN_EVT_LEN = 13U;
static constexpr uint32_t RTBTP_LE_CANCEL_CC_EVT_LEN = 21U;

static inline uint32_t rtbtClampIdleMs(uint32_t ms)
{
    if (ms == 0) return 0;
    if (ms < RTBTP_MIN_IDLE_MS) return RTBTP_MIN_IDLE_MS;
    if (ms > RTBTP_MAX_IDLE_MS) return RTBTP_MAX_IDLE_MS;
    return ms;
}

static inline bool rtbtIsInterruptInEndpoint(uint8_t address, uint8_t epType, uint8_t interruptType)
{
    return (address & 0x80U) != 0 && epType == interruptType;
}

enum class RtbtHciAction {
    None = 0,
    Drop,
    Rewrite,
};

/**
 * Pure, bounds-checked LE HCI event handler shared by RealtekBTPatcher and
 * host ASan/UBSan tests. Matches the v1.0.3 single-event rewrite behavior and
 * also resets/suppresses on LE Enhanced Connection Complete (subevent 0x0A).
 */
static inline RtbtHciAction rtbtProcessLeHciEvent(
    uint8_t *buf,
    uint32_t readLen,
    uint32_t bufCap,
    uint64_t nowMs,
    bool enableBleFix,
    int32_t *remoteReadCount,
    int32_t *leMetaStage,
    bool *suppressDupCancel,
    uint64_t *suppressDupDeadlineMs,
    uint32_t *outLen)
{
    if (!buf || !outLen || readLen < 2 || bufCap < readLen) {
        return RtbtHciAction::None;
    }
    *outLen = readLen;

    const uint8_t evt = buf[0];
    const uint8_t paramLen = buf[1];
    if (((uint32_t)paramLen + 2U) > readLen) {
        return RtbtHciAction::None;
    }

    // Disconnection Complete (0x05) ends per-attempt LE gates.
    if (evt == 0x05) {
        if (remoteReadCount) __atomic_store_n(remoteReadCount, 0, __ATOMIC_RELEASE);
        if (leMetaStage) __atomic_store_n(leMetaStage, 0, __ATOMIC_RELEASE);
        return RtbtHciAction::None;
    }

    if (!enableBleFix) {
        return RtbtHciAction::None;
    }

    // LE Connection Complete (0x01) and LE Enhanced Connection Complete (0x0A).
    if (evt == 0x3E && paramLen >= 2 && (buf[2] == 0x01 || buf[2] == 0x0A)) {
        if (suppressDupCancel && __atomic_load_n(suppressDupCancel, __ATOMIC_ACQUIRE)) {
            uint64_t deadline = suppressDupDeadlineMs
                ? __atomic_load_n(suppressDupDeadlineMs, __ATOMIC_ACQUIRE)
                : 0ULL;
            if (nowMs > deadline) {
                __atomic_store_n(suppressDupCancel, false, __ATOMIC_RELEASE);
            } else if (paramLen >= 4 && buf[3] == 0x02) {
                __atomic_store_n(suppressDupCancel, false, __ATOMIC_RELEASE);
                if (suppressDupDeadlineMs) {
                    __atomic_store_n(suppressDupDeadlineMs, 0ULL, __ATOMIC_RELEASE);
                }
                if (remoteReadCount) __atomic_store_n(remoteReadCount, 0, __ATOMIC_RELEASE);
                if (leMetaStage) __atomic_store_n(leMetaStage, 0, __ATOMIC_RELEASE);
                *outLen = 0;
                return RtbtHciAction::Drop;
            }
        }
        if (remoteReadCount) __atomic_store_n(remoteReadCount, 0, __ATOMIC_RELEASE);
        if (leMetaStage) __atomic_store_n(leMetaStage, 0, __ATOMIC_RELEASE);
        return RtbtHciAction::None;
    }

    // Command Complete (0x0E) for LE Read Local Supported Features (0x2003):
    // clear LE 2M PHY (byte 1, bit 0) for rtl8761bu wait-for-phy workaround.
    if (evt == 0x0E && paramLen >= 12 &&
        buf[3] == 0x03 && buf[4] == 0x20 && buf[5] == 0x00) {
        if (buf[7] & 0x01U) {
            buf[7] &= (uint8_t)~0x01U;
            return RtbtHciAction::Rewrite;
        }
        return RtbtHciAction::None;
    }

    // Command Complete (0x0E) for LE Create Connection Cancel (0x200E):
    // append synthetic LE Connection Complete (status 0x02) and arm 500 ms
    // duplicate suppression window.
    if (evt == 0x0E && paramLen >= 4 &&
        buf[3] == 0x0E && buf[4] == 0x20 && buf[5] == 0x00) {
        if ((bufCap - readLen) >= RTBTP_LE_CANCEL_CC_EVT_LEN) {
            static const uint8_t kCancelComplete[RTBTP_LE_CANCEL_CC_EVT_LEN] = {
                0x3E, 0x13, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00
            };
            memcpy(buf + readLen, kCancelComplete, sizeof(kCancelComplete));
            *outLen = readLen + (uint32_t)sizeof(kCancelComplete);
            if (suppressDupDeadlineMs) {
                __atomic_store_n(suppressDupDeadlineMs, nowMs + 500ULL, __ATOMIC_RELEASE);
            }
            if (suppressDupCancel) {
                __atomic_store_n(suppressDupCancel, true, __ATOMIC_RELEASE);
            }
            return RtbtHciAction::Rewrite;
        }
        return RtbtHciAction::None;
    }

    // LE Read Remote Features Complete (LE Meta 0x04, status success):
    // append one LE Data Length Change event (0x07) with the real handle.
    if (evt == 0x3E && paramLen >= 12 && buf[2] == 0x04 && buf[3] == 0x00 &&
        remoteReadCount && leMetaStage &&
        __atomic_load_n(remoteReadCount, __ATOMIC_ACQUIRE) > 0 &&
        __atomic_load_n(leMetaStage, __ATOMIC_ACQUIRE) == 0) {
        if ((bufCap - readLen) >= RTBTP_LE_DATA_LEN_EVT_LEN) {
            static const uint8_t kDataLenChange[RTBTP_LE_DATA_LEN_EVT_LEN] = {
                0x3E, 0x0B, 0x07, 0x00, 0x00, 0x1B, 0x00, 0x48,
                0x01, 0x1B, 0x00, 0x48, 0x01
            };
            uint8_t *dst = buf + readLen;
            memcpy(dst, kDataLenChange, sizeof(kDataLenChange));
            dst[3] = buf[4];
            dst[4] = buf[5];
            __atomic_store_n(leMetaStage, 1, __ATOMIC_RELEASE);
            __atomic_store_n(remoteReadCount, 0, __ATOMIC_RELEASE);
            *outLen = readLen + (uint32_t)sizeof(kDataLenChange);
            return RtbtHciAction::Rewrite;
        }
    }

    return RtbtHciAction::None;
}

#endif /* rtbtp_hci_rewrite_h */
