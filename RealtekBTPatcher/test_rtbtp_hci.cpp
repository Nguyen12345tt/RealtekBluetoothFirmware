#include "rtbtp_hci_rewrite.h"

#include <assert.h>
#include <stdio.h>

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

int main()
{
    // 1. Static Random Address MSB complies with BT Core Spec (top 2 bits == 11b)
    static_assert((RTBTP_STATIC_RANDOM_ADDR_MSB & 0xC0U) == 0xC0U, "Static Random Address must have MSBs 11b");
    assert(RTBTP_STATIC_RANDOM_ADDR_MSB == 0xEBU);

    // 2. rtbtidle clamping keeps 0 disabled and clamps non-zero into [250, 60000]
    assert(rtbtClampIdleMs(0) == 0);
    assert(rtbtClampIdleMs(1) == 250);
    assert(rtbtClampIdleMs(249) == 250);
    assert(rtbtClampIdleMs(250) == 250);
    assert(rtbtClampIdleMs(2000) == 2000);
    assert(rtbtClampIdleMs(60000) == 60000);
    assert(rtbtClampIdleMs(999999) == 60000);

    // 3. Interrupt IN endpoint filter rejects OUT endpoints and non-interrupt types
    assert(rtbtIsInterruptInEndpoint(0x81, 3, 3));
    assert(!rtbtIsInterruptInEndpoint(0x01, 3, 3));
    assert(!rtbtIsInterruptInEndpoint(0x82, 2, 3));
    assert(!rtbtIsInterruptInEndpoint(0x02, 2, 3));

    // 4. Disconnection Complete (0x05) resets LE gate even with enableBleFix=false
    {
        uint8_t disc[6] = { 0x05, 0x04, 0x00, 0x40, 0x00, 0x13 };
        int32_t rr = 1, stage = 1;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(disc, 6, 64, 100, false, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
        assert(rr == 0 && stage == 0 && outLen == 6);
    }

    // 5. LE Create Connection Cancel (0x200E) appends synthetic 0x02 and arms 500 ms window
    {
        uint8_t buf[64] = { 0x0E, 0x04, 0x01, 0x0E, 0x20, 0x00 };
        int32_t rr = 0, stage = 0;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(buf, 6, sizeof(buf), 1000, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::Rewrite);
        assert(outLen == 6 + RTBTP_LE_CANCEL_CC_EVT_LEN);
        assert(buf[6] == 0x3E && buf[7] == 0x13 && buf[8] == 0x01 && buf[9] == 0x02);
        assert(sup && dl == 1500);

        // Trailing real LE Connection Complete (0x01, status 0x02) inside window is dropped
        uint8_t cc[21] = { 0x3E, 0x13, 0x01, 0x02 };
        assert(rtbtProcessLeHciEvent(cc, sizeof(cc), sizeof(cc), 1200, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::Drop);
        assert(outLen == 0 && !sup && dl == 0);
    }

    // 6. Enhanced Connection Complete (0x0A, status 0x02) inside window is dropped and resets gates
    {
        uint8_t ecc[33] = { 0x3E, 0x1F, 0x0A, 0x02 };
        int32_t rr = 1, stage = 1;
        bool sup = true;
        uint64_t dl = 2000;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(ecc, sizeof(ecc), sizeof(ecc), 1800, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::Drop);
        assert(outLen == 0 && !sup && dl == 0 && rr == 0 && stage == 0);

        // Expired window allows genuine 0x0A (status 0x02) through and still resets gates
        rr = 1; stage = 1; sup = true; dl = 1000;
        assert(rtbtProcessLeHciEvent(ecc, sizeof(ecc), sizeof(ecc), 1500, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
        assert(outLen == sizeof(ecc) && !sup && rr == 0 && stage == 0);
    }

    // 7. LE Create Connection Cancel with insufficient buffer capacity leaves packet untouched
    {
        uint8_t buf[10] = { 0x0E, 0x04, 0x01, 0x0E, 0x20, 0x00 };
        int32_t rr = 0, stage = 0;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(buf, 6, sizeof(buf), 1000, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
        assert(outLen == 6 && !sup);
    }

    // 8. LE Read Local Supported Features (0x2003) clears LE 2M PHY bit (byte 1, bit 0)
    {
        uint8_t buf[14] = { 0x0E, 0x0C, 0x01, 0x03, 0x20, 0x00, 0xFF, 0x03 };
        int32_t rr = 0, stage = 0;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(buf, 14, sizeof(buf), 100, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::Rewrite);
        assert(outLen == 14 && buf[7] == 0x02);
        // Second call sees bit already clear -> None
        assert(rtbtProcessLeHciEvent(buf, 14, sizeof(buf), 100, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
    }

    // 9. Single-event LE Data Length Change append on LE Read Remote Features Complete (0x04)
    {
        uint8_t buf[64] = { 0x3E, 0x0C, 0x04, 0x00, 0x41, 0x00, 1, 2, 3, 4, 5, 6, 7, 8 };
        int32_t rr = 1, stage = 0;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(buf, 14, sizeof(buf), 100, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::Rewrite);
        assert(outLen == 14 + RTBTP_LE_DATA_LEN_EVT_LEN);
        assert(buf[14] == 0x3E && buf[15] == 0x0B && buf[16] == 0x07 && buf[17] == 0x41 && buf[18] == 0x00);
        assert(rr == 0 && stage == 1);
        // Subsequent 0x04 does not append again
        assert(rtbtProcessLeHciEvent(buf, 14, sizeof(buf), 100, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
        assert(outLen == 14);
    }

    // 10. Truncated parameter length is a safe no-op
    {
        uint8_t buf[6] = { 0x0E, 0x0A, 0x01, 0x0E, 0x20, 0x00 };
        int32_t rr = 1, stage = 0;
        bool sup = false;
        uint64_t dl = 0;
        uint32_t outLen = 0;
        assert(rtbtProcessLeHciEvent(buf, 6, sizeof(buf), 100, true, &rr, &stage, &sup, &dl, &outLen) == RtbtHciAction::None);
        assert(outLen == 6 && !sup && rr == 1);
    }

    // 11. Fuzz 25,000 random packets under ASan/UBSan
    uint32_t seed = 0xC0FFEE42U;
    for (int i = 0; i < 25000; ++i) {
        uint8_t buf[320];
        uint32_t readLen = xorshift32(&seed) % 260U;
        uint32_t cap = readLen + (xorshift32(&seed) % 48U);
        if (cap > sizeof(buf)) cap = sizeof(buf);
        if (readLen > cap) readLen = cap;
        for (uint32_t j = 0; j < readLen; ++j) buf[j] = (uint8_t)(xorshift32(&seed) & 0xFFU);
        int32_t rr = (int32_t)(xorshift32(&seed) % 3U);
        int32_t stage = (int32_t)(xorshift32(&seed) % 3U);
        bool sup = (xorshift32(&seed) & 1U) != 0;
        uint64_t now = (uint64_t)(xorshift32(&seed) % 2000U);
        uint64_t dl = (uint64_t)(xorshift32(&seed) % 2000U);
        bool ble = (xorshift32(&seed) & 1U) != 0;
        uint32_t outLen = 9999U;
        RtbtHciAction act = rtbtProcessLeHciEvent(buf, readLen, cap, now, ble, &rr, &stage, &sup, &dl, &outLen);
        if (act == RtbtHciAction::Rewrite) {
            assert(outLen >= readLen && outLen <= cap);
        } else if (act == RtbtHciAction::Drop) {
            assert(outLen == 0);
        }
    }

    printf("ALL RealtekBTPatcher HCI rewrite tests + 25,000 fuzz PASS\n");
    return 0;
}
