//
//  Hci.h
//  RealtekBluetoothFirmware
//
//  Created by Nguyen12345tt on 2026/12/06.
//  Copyright © 2026 Nguyen12345tt. All rights reserved.
//
//  Based on the IntelBluetoothFirmware skeleton
//  originally created by zxystd <zxystd@foxmail.com> and maintained by lshbluesky.
//  SPDX-License-Identifier: GPL-3.0-only
//

#ifndef Hci_h
#define Hci_h

#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint16_t    opcode;    /* OCF & OGF (little-endian) */
    uint8_t     len;
    uint8_t     data[];
} HciCommandHdr;

typedef struct __attribute__((packed)) {
    uint8_t     evt;
    uint8_t     len;
} HciEventHdr;

typedef struct __attribute__((packed)) {
    HciEventHdr evt;
    uint8_t     numCommands;
    uint16_t    opcode;
    uint8_t     data[];
} HciResponse;

typedef struct __attribute__((packed)) {
    uint8_t     status;
    uint8_t     numCommands;
    uint16_t    opcode;
} HciCmdStatus;

typedef struct __attribute__((packed)) {
    uint8_t     status;
    uint8_t     hci_ver;
    uint16_t    hci_rev;
    uint8_t     lmp_ver;
    uint16_t    manufacturer;
    uint16_t    lmp_subver;
} HciRpReadLocalVersion;

/* ---- HCI Events ---- */
#define HCI_EV_CMD_COMPLETE                     0x0e
#define HCI_EV_CMD_STATUS                       0x0f
#define HCI_EV_HARDWARE_ERROR                   0x10
#define HCI_EV_LE_META                          0x3e
#define HCI_EV_VENDOR                           0xff

/* ---- HCI Timeouts (ms) ---- */
#define HCI_INIT_TIMEOUT                        10000   /* 10 seconds */
#define HCI_CMD_TIMEOUT                         2000    /*  2 seconds */

/* ---- HCI Bus Types (matching Linux hci.h) ---- */
#define HCI_VIRTUAL                             0
#define HCI_USB                                 1
#define HCI_PCCARD                              2
#define HCI_UART                                3
#define HCI_RS232                               4
#define HCI_PCI                                 5
#define HCI_SDIO                                6

/* ---- Standard HCI Commands ---- */
#define HCI_OP_RESET                            0x0c03
#define HCI_OP_READ_LOCAL_VERSION               0x1001

/* ---- Realtek Vendor HCI Commands ---- */
#define HCI_OP_RTL_DOWNLOAD_FW                  0xfc20
#define HCI_OP_RTL_READ_REG16                   0xfc61
#define HCI_OP_RTL_DROP_FW                      0xfc66
#define HCI_OP_RTL_READ_ROM_VERSION             0xfc6d
#define HCI_OP_RTL_COREDUMP                     0xfcff

/* ---- Packet Header Sizes ---- */
#define HCI_COMMAND_HDR_SIZE                    3
#define HCI_EVENT_HDR_SIZE                      2
#define HCI_CMD_COMPLETE_HDR_SIZE               5       /* HciEventHdr(2) + numCommands(1) + opcode(2) */
#define CMD_BUF_MAX_SIZE                        260

#endif /* Hci_h */
