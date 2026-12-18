/* USBHS composite CDC+MSC descriptors (see usbhs_desc.h).
 * Written from the USB 2.0 spec ch. 9, the CDC 1.1 ACM
 * subclass spec and the MSC Bulk-Only Transport spec; the CDC
 * functional descriptors mirror our USBFS stack (usb_desc.c).
 * Layout (106 bytes): 9 config + 8 IAD(CDC) + 9 iface0 +
 * 19 CDC functional + 7 EP3 + 9 iface1 + 7 EP4 + 7 EP5 +
 * 8 IAD(MSC) + 9 iface2 + 7 EP1 + 7 EP2. HS and FS sets
 * differ only in bulk wMaxPacketSize and the EP3 bInterval
 * encoding; other-speed sets are the same bytes with type
 * 0x07, kept as const arrays so no RAM copy buffer is needed. */

#include "usbhs_desc.h"

/* Device descriptor: EF/02/01 = miscellaneous / common class /
 * IAD, so each function binds its own host driver. */
const uint8_t USBHS_DevDescr[] =
{
    0x12, 0x01,                         /* bLength, DEVICE */
    0x00, 0x02,                         /* bcdUSB 2.00 */
    0xEF, 0x02, 0x01,                   /* class/sub/proto: IAD */
    USBHS_EP0_SIZE,                     /* bMaxPacketSize0 64 */
    (uint8_t)USBHS_DEF_VID, (uint8_t)(USBHS_DEF_VID >> 8),
    (uint8_t)USBHS_DEF_PID, (uint8_t)(USBHS_DEF_PID >> 8),
    (uint8_t)USBHS_DEF_BCD_DEVICE, (uint8_t)(USBHS_DEF_BCD_DEVICE >> 8),
    0x01,                               /* iManufacturer */
    0x02,                               /* iProduct */
    0x03,                               /* iSerialNumber */
    0x01,                               /* bNumConfigurations */
};

/* Configuration set builder. bmAttributes 0x80 = bus-powered,
 * no remote wakeup (board is USB-powered); bMaxPower 0x32 =
 * 100 mA, same claim as the FS stack. EP3 bInterval: 4 at HS
 * (2^3 microframes = 1 ms), 1 at FS (1 ms). */
#define USBHS_CFG_SET(type, pkt, intv)                                \
{                                                                     \
    0x09, (type), 0x6A, 0x00, 0x03, 0x01, 0x00, 0x80, 0x32,           \
    /* IAD: CDC function, interfaces 0-1, 02/02/01 */                 \
    0x08, 0x0B, USBHS_IF_CDC_CTRL, 0x02, 0x02, 0x02, 0x01, 0x00,      \
    /* Interface 0: CDC control (ACM), 1 endpoint */                  \
    0x09, 0x04, USBHS_IF_CDC_CTRL, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,\
    0x05, 0x24, 0x00, 0x10, 0x01,       /* header, bcdCDC 1.10 */      \
    0x05, 0x24, 0x01, 0x00, 0x01,       /* call mgmt, data iface 1 */  \
    0x04, 0x24, 0x02, 0x02,             /* ACM: line coding + ctl */   \
    0x05, 0x24, 0x06, 0x00, 0x01,       /* union: master 0, slave 1 */ \
    /* EP3 interrupt IN, notification, 16 B both speeds */            \
    0x07, 0x05, USBHS_CDC_EP_INT_ADDR, 0x03,                          \
    (uint8_t)USBHS_CDC_INT_SIZE, 0x00, (intv),                        \
    /* Interface 1: CDC data, 2 endpoints */                          \
    0x09, 0x04, USBHS_IF_CDC_DATA, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,\
    0x07, 0x05, USBHS_CDC_EP_OUT_ADDR, 0x02,                          \
    (uint8_t)(pkt), (uint8_t)((pkt) >> 8), 0x00,                      \
    0x07, 0x05, USBHS_CDC_EP_IN_ADDR, 0x02,                           \
    (uint8_t)(pkt), (uint8_t)((pkt) >> 8), 0x00,                      \
    /* IAD: MSC function, interface 2, 08/06/50 */                    \
    0x08, 0x0B, USBHS_IF_MSC, 0x01, 0x08, 0x06, 0x50, 0x00,           \
    /* Interface 2: MSC BOT (SCSI), 2 endpoints */                    \
    0x09, 0x04, USBHS_IF_MSC, 0x00, 0x02, 0x08, 0x06, 0x50, 0x00,     \
    0x07, 0x05, USBHS_EP_OUT_ADDR, 0x02,                              \
    (uint8_t)(pkt), (uint8_t)((pkt) >> 8), 0x00,                      \
    0x07, 0x05, USBHS_EP_IN_ADDR, 0x02,                               \
    (uint8_t)(pkt), (uint8_t)((pkt) >> 8), 0x00,                      \
}

const uint8_t USBHS_CfgDescr_HS[]   = USBHS_CFG_SET(0x02, USBHS_HS_PACK_SIZE, 0x04);
const uint8_t USBHS_CfgDescr_FS[]   = USBHS_CFG_SET(0x02, USBHS_FS_PACK_SIZE, 0x01);
const uint8_t USBHS_OtherSpeed_HS[] = USBHS_CFG_SET(0x07, USBHS_FS_PACK_SIZE, 0x01);
const uint8_t USBHS_OtherSpeed_FS[] = USBHS_CFG_SET(0x07, USBHS_HS_PACK_SIZE, 0x04);

_Static_assert(sizeof(USBHS_CfgDescr_HS) == 106, "HS cfg size");
_Static_assert(sizeof(USBHS_CfgDescr_FS) == 106, "FS cfg size");
_Static_assert(sizeof(USBHS_OtherSpeed_HS) == 106, "OS HS cfg size");
_Static_assert(sizeof(USBHS_OtherSpeed_FS) == 106, "OS FS cfg size");

/* Device qualifier: mirrors device class fields; the other
 * speed also has one configuration with EP0 = 64. */
const uint8_t USBHS_QualifierDescr[] =
{
    0x0A, 0x06,                         /* bLength, DEVICE_QUALIFIER */
    0x00, 0x02,                         /* bcdUSB 2.00 */
    0xEF, 0x02, 0x01,                   /* class/sub/proto: IAD */
    USBHS_EP0_SIZE,                     /* bMaxPacketSize0 */
    0x01,                               /* bNumConfigurations */
    0x00,                               /* reserved */
};

const uint8_t USBHS_LangDescr[] =
{
    0x04, 0x03, 0x09, 0x04              /* en-US */
};

/* Manufacturer: "wch.cn" (same as FS port) */
const uint8_t USBHS_ManuInfo[] =
{
    0x0E, 0x03, 'w', 0, 'c', 0, 'h', 0, '.', 0, 'c', 0, 'n', 0
};

/* Product: "CH32V307 FLASH PROG HS" (22 chars, 46 bytes) */
const uint8_t USBHS_ProdInfo[] =
{
    0x2E, 0x03,
    'C',0,'H',0,'3',0,'2',0,'V',0,'3',0,'0',0,'7',0,' ',0,'F',0,'L',0,'A',0,'S',0,
    'H',0,' ',0,'P',0,'R',0,'O',0,'G',0,' ',0,'H',0,'S',0
};

_Static_assert(sizeof(USBHS_ProdInfo) == 0x2E, "prod desc len");
_Static_assert(sizeof(USBHS_ManuInfo) == 0x0E, "manu desc len");

/* Serial: "0123456789" (same as FS port) */
const uint8_t USBHS_SerNumInfo[] =
{
    0x16, 0x03, '0', 0, '1', 0, '2', 0, '3', 0, '4', 0, '5', 0,
                '6', 0, '7', 0, '8', 0, '9', 0
};

_Static_assert(sizeof(USBHS_DevDescr) == 0x12, "dev desc len");
_Static_assert(sizeof(USBHS_QualifierDescr) == 0x0A, "qual desc len");
_Static_assert(sizeof(USBHS_LangDescr) == 0x04, "lang desc len");
_Static_assert(sizeof(USBHS_SerNumInfo) == 0x16, "serial desc len");
