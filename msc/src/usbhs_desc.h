/* USBHS (PB6/PB7) composite CDC+MSC descriptors for v3.
 * Single-cable: CDC ACM (interfaces 0-1) + MSC BOT (interface
 * 2) on the high-speed port; the USBFS port is unused.
 * Device class EF/02/01 (IAD), bcdUSB 2.00. VID reused from
 * v2.3 (0x1A86); PID 0xFE10, bumped from the MSC-only 0xFE0E
 * so hosts enumerate a fresh composite instance instead of
 * reusing the cached MSC-only one. */
#ifndef USBHS_DESC_H
#define USBHS_DESC_H

#include <stdint.h>

#define USBHS_DEF_VID        0x1A86u
#define USBHS_DEF_PID        0xFE10u /* CDC+MSC composite, USBHS */
#define USBHS_DEF_BCD_DEVICE 0x0100u

#define USBHS_EP0_SIZE       64u
#define USBHS_HS_PACK_SIZE   512u /* bulk max packet, high speed */
#define USBHS_FS_PACK_SIZE   64u  /* bulk max packet, full speed */
#define USBHS_CDC_INT_SIZE   16u  /* EP3 notification, both speeds */

/* Interface numbers: CDC control 0, CDC data 1, MSC 2. */
#define USBHS_IF_CDC_CTRL    0u
#define USBHS_IF_CDC_DATA    1u
#define USBHS_IF_MSC         2u

/* Endpoint addresses. MSC: EP1 bulk OUT (CBW/WRITE), EP2 bulk
 * IN (READ/CSW), class 08/06/50. CDC: EP3 interrupt IN
 * (notification), EP4 bulk OUT (RX), EP5 bulk IN (TX). */
#define USBHS_EP_OUT_ADDR     0x01u
#define USBHS_EP_IN_ADDR      0x82u
#define USBHS_CDC_EP_INT_ADDR 0x83u
#define USBHS_CDC_EP_OUT_ADDR 0x04u
#define USBHS_CDC_EP_IN_ADDR  0x85u

extern const uint8_t USBHS_DevDescr[];        /* 18, EF/02/01 */
extern const uint8_t USBHS_CfgDescr_HS[];     /* 106, bulk 512 */
extern const uint8_t USBHS_CfgDescr_FS[];     /* 106, bulk 64 */
extern const uint8_t USBHS_OtherSpeed_HS[];  /* FS cfg, type 0x07;
                                                 served at HS */
extern const uint8_t USBHS_OtherSpeed_FS[];  /* HS cfg, type 0x07;
                                                 served at FS */
extern const uint8_t USBHS_QualifierDescr[];  /* 10, type 0x06 */
extern const uint8_t USBHS_LangDescr[];
extern const uint8_t USBHS_ManuInfo[];
extern const uint8_t USBHS_ProdInfo[];        /* "CH32V307 FLASH PROG HS" */
extern const uint8_t USBHS_SerNumInfo[];

#define USBHS_DEV_DESC_LEN       ((uint16_t)USBHS_DevDescr[0])
#define USBHS_CFG_HS_DESC_LEN    ((uint16_t)USBHS_CfgDescr_HS[2] | \
                                  ((uint16_t)USBHS_CfgDescr_HS[3] << 8))
#define USBHS_CFG_FS_DESC_LEN    ((uint16_t)USBHS_CfgDescr_FS[2] | \
                                  ((uint16_t)USBHS_CfgDescr_FS[3] << 8))
#define USBHS_QUALIFIER_DESC_LEN ((uint16_t)USBHS_QualifierDescr[0])
#define USBHS_LANG_DESC_LEN      ((uint16_t)USBHS_LangDescr[0])
#define USBHS_MANU_DESC_LEN      ((uint16_t)USBHS_ManuInfo[0])
#define USBHS_PROD_DESC_LEN      ((uint16_t)USBHS_ProdInfo[0])
#define USBHS_SN_DESC_LEN        ((uint16_t)USBHS_SerNumInfo[0])

#endif /* USBHS_DESC_H */
