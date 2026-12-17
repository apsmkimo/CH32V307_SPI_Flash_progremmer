/********************************** (C) COPYRIGHT *******************************
 * File Name          : usb_desc.c
 * Author             : WCH (CDC base) + MSC composite extension
 * Description        : USBFS composite CDC (EP1/2/3) + MSC BOT
 *                      (EP4 OUT / EP5 IN) descriptors with IADs.
 *                      Device class EF/02/01 (IAD), bcdUSB 2.00.
 *                      PID bumped FE0C -> FE0D so hosts do not
 *                      reuse the old CDC-only device instance.
*********************************************************************************
* Copyright (c) 2021 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/

#include "usb_desc.h"

/* Device Descriptor */
const uint8_t  MyDevDescr[] =
{
    0x12,       // bLength
    0x01,       // bDescriptorType (Device)
    0x00, 0x02, // bcdUSB 2.00 (required for IAD)
    0xEF,       // bDeviceClass (miscellaneous, IAD)
    0x02,       // bDeviceSubClass (common class)
    0x01,       // bDeviceProtocol (IAD)
    DEF_USBD_UEP0_SIZE,   // bMaxPacketSize0 64
    (uint8_t)DEF_USB_VID, (uint8_t)(DEF_USB_VID >> 8),  // idVendor 0x1A86
    (uint8_t)DEF_USB_PID, (uint8_t)(DEF_USB_PID >> 8),  // idProduct 0xFE0D
    DEF_IC_PRG_VER, 0x00, // bcdDevice
    0x01,       // iManufacturer (String Index)
    0x02,       // iProduct (String Index)
    0x00,       // iSerialNumber (String Index)
    0x01,       // bNumConfigurations 1
};

/* Configuration Descriptor: 106 bytes total.
 *   9 config + 8 IAD(CDC) + 9 iface0 + 19 CDC functional
 *   + 7 EP1 + 9 iface1 + 7 EP2 + 7 EP3
 *   + 8 IAD(MSC) + 9 iface2 + 7 EP4 + 7 EP5 = 106 (0x6A) */
const uint8_t  MyCfgDescr[] =
{
    /* Configure descriptor: wTotalLength 0x006A, 3 interfaces */
    0x09, 0x02, 0x6A, 0x00, 0x03, 0x01, 0x00, 0x80, 0x32,

    /* IAD: CDC function, interfaces 0-1 */
    0x08, 0x0B, 0x00, 0x02, 0x02, 0x02, 0x01, 0x00,

    /* Interface 0 (CDC control) descriptor */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01,  0x00,

    /* Functional Descriptors */
    0x05, 0x24, 0x00, 0x10, 0x01,
    0x05, 0x24, 0x01, 0x00, 0x01,
    0x04, 0x24, 0x02, 0x02,
    0x05, 0x24, 0x06, 0x00, 0x01,

    /* Interrupt endpoint descriptor (EP1 IN) */
    0x07, 0x05, 0x81, 0x03, (uint8_t)DEF_USBD_ENDP1_SIZE, (uint8_t)( DEF_USBD_ENDP1_SIZE >> 8 ), 0x01,

    /* Interface 1 (CDC data) descriptor */
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,

    /* Endpoint descriptor (EP2 OUT bulk) */
    0x07, 0x05, 0x02, 0x02, (uint8_t)DEF_USBD_ENDP2_SIZE, (uint8_t)( DEF_USBD_ENDP2_SIZE >> 8 ), 0x00,

    /* Endpoint descriptor (EP3 IN bulk) */
    0x07, 0x05, 0x83, 0x02, (uint8_t)DEF_USBD_ENDP3_SIZE, (uint8_t)( DEF_USBD_ENDP3_SIZE >> 8 ), 0x00,

    /* IAD: MSC function, interface 2 */
    0x08, 0x0B, 0x02, 0x01, 0x08, 0x06, 0x50, 0x00,

    /* Interface 2 (MSC: class 08, subclass 06 SCSI, proto 50 BOT) */
    0x09, 0x04, 0x02, 0x00, 0x02, 0x08, 0x06, 0x50, 0x00,

    /* Endpoint descriptor (EP4 OUT bulk, CBW/WRITE data) */
    0x07, 0x05, 0x04, 0x02, (uint8_t)DEF_USBD_ENDP4_SIZE, (uint8_t)( DEF_USBD_ENDP4_SIZE >> 8 ), 0x00,

    /* Endpoint descriptor (EP5 IN bulk, READ data/CSW) */
    0x07, 0x05, 0x85, 0x02, (uint8_t)DEF_USBD_ENDP5_SIZE, (uint8_t)( DEF_USBD_ENDP5_SIZE >> 8 ), 0x00,
};

/* Language Descriptor */
const uint8_t  MyLangDescr[] =
{
    0x04, 0x03, 0x09, 0x04
};

/* Manufacturer Descriptor */
const uint8_t  MyManuInfo[] =
{
    0x0E, 0x03, 'w', 0, 'c', 0, 'h', 0, '.', 0, 'c', 0, 'n', 0
};

/* Product Information: "CH32V307 Flash Prog" (19 chars) */
const uint8_t  MyProdInfo[] =
{
    0x28, 0x03,
    'C',0,'H',0,'3',0,'2',0,'V',0,'3',0,'0',0,'7',0,' ',0,
    'F',0,'l',0,'a',0,'s',0,'h',0,' ',0,'P',0,'r',0,'o',0,'g',0
};

/* Serial Number Information */
const uint8_t  MySerNumInfo[] =
{
    0x16, 0x03, '0', 0, '1', 0, '2', 0, '3', 0, '4', 0, '5', 0
              , '6', 0, '7', 0, '8', 0, '9', 0
};
