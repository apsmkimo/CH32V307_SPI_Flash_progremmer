/* USBHS device driver (CH32V307, PB6/PB7) for v3 single-cable
 * composite: CDC ACM (interfaces 0-1) + MSC BOT (interface 2).
 * EP0 control, EP1 MSC bulk OUT, EP2 MSC bulk IN, EP3 CDC
 * interrupt IN (notification, always NAKed), EP4 CDC bulk OUT,
 * EP5 CDC bulk IN. Bulk packets are 512 B at high speed, 64 B
 * at full-speed fallback (IN queues chunked by the ISR).
 * Single-buffered DMA, manual data toggle.
 *
 * MSC transport contract with msc.c (v3.5 ring):
 *  - OUT: EP1 DMA lands in a private buffer; the ISR copies
 *    each packet into an 8KB software ring (out_ring.h,
 *    16 x 512B) and immediately re-ACKs EP1, NAKing only
 *    when the ring is full, so USB receive overlaps the main
 *    loop's SPI erase/program. usbhs_out_pump() (main loop,
 *    called from msc_poll's BOT step) moves the oldest ring
 *    packet into the usbhs_out_buf staging buffer and sets
 *    usbhs_out_len + usbhs_out_ready; the consumer processes
 *    it, clears usbhs_out_ready, and calls
 *    usbhs_out_release() (re-ACKs EP1 if the ring has space).
 *    Stall / BOT reset / clear-halt / bus reset flush the
 *    ring and staging. usbhs_out_ring_peak is the max ring
 *    occupancy (0..16) since init, for the CDC 'm' status.
 *  - IN: USBHS_Endp_DataUp() copies <=512 bytes into the EP2
 *    DMA buffer and queues it (len 0 = ZLP). Returns 0 if
 *    queued, 1 if busy/halted/oversize. USBHS_Endp_Busy is set
 *    on queue and cleared by the ISR when the last packet
 *    completes.
 *
 * CDC transport contract with main.c:
 *  - RX: EP4 packets (<=512 B) are split into 64 B entries of
 *    the cdc_echo.h ring (cdc_rx_buf/len/head/tail, defined in
 *    usbhs_device.c now that the FS stack is out of the build).
 *    Flow control is lossless: if the ring cannot take the
 *    whole packet, the remainder stays in the EP4 DMA buffer
 *    and EP4 is NAKed; it is drained into the ring as the main
 *    loop frees slots (drain runs on EP5 IN completion and on
 *    USBHS_CDC_DataUp()/usbhs_out_release() entry), then EP4
 *    is re-ACKed. ZLP OUT packets are not ringed.
 *  - TX: USBHS_CDC_DataUp() copies <=512 bytes into the EP5
 *    DMA buffer and queues it (len 0 = ZLP). Returns 0 if
 *    queued, 1 if busy/halted/oversize/not configured.
 *    USBHS_CDC_Busy mirrors USBHS_Endp_Busy semantics. Caller
 *    chunks to <=512; no automatic ZLP is appended after an
 *    exact-multiple send (CDC is a stream, hosts do not need
 *    one; queue len 0 explicitly if ever required).
 *  - cdc_dtr / cdc_banner_req follow SET_CONTROL_LINE_STATE
 *    (banner requested on each DTR 0->1 assert), as the FS
 *    stack did; both clear on bus reset / SET_CONFIGURATION.
 *
 * Stall helpers: usbhs_ep_stall() accepts 0x01/0x82 (MSC) and
 * 0x83/0x04/0x85 (CDC); usbhs_ep_nak_in() is EP2 only. While
 * an endpoint is halted, release/DataUp will not un-stall it;
 * only CLEAR_FEATURE(halt), BOT reset (MSC EPs), bus reset or
 * SET_CONFIGURATION clears the halt (toggle back to DATA0).
 *
 * Callbacks the parent provides (declared below): msc_on_bus_reset
 * (bus reset and SET_CONFIGURATION), msc_bot_reset (class 0xFF
 * on interface 2, called after MSC endpoint toggles/halts are
 * already reset), msc_on_clear_halt (0x01 or 0x82 only, after
 * toggle reset), and Delay_Us from main.c. Compiles with or
 * without MSC_TRANSPORT_HS.
 */
#ifndef USBHS_DEVICE_H
#define USBHS_DEVICE_H

#include <stdint.h>
#include "cdc_echo.h" /* cdc_rx_* ring + cdc_dtr/cdc_banner_req */

void USBHS_RCC_Init(void);    /* idempotent; see .c clock notes */
void USBHS_Device_Init(void); /* endpoints, pull-up, IRQ enable */

extern volatile uint8_t USBHS_DevConfig;  /* SET_CONFIGURATION value */
extern volatile uint8_t USBHS_SpeedHigh;  /* 1 = HS, 0 = FS fallback */

/* EP1 MSC OUT path */
extern __attribute__((aligned(4))) uint8_t usbhs_out_buf[512];
extern volatile uint8_t  usbhs_out_ready;
extern volatile uint16_t usbhs_out_len;
extern volatile uint32_t usbhs_out_ring_peak;
uint32_t usbhs_out_ring_count(void); /* v3.9 diagnostics */
uint32_t usbhs_ep1_state(void);      /* bit0 pend bit1 halted */
void usbhs_out_pump(void);    /* ring -> staging, main loop */
void usbhs_out_flush(void);   /* drop queued OUT, main loop */
void usbhs_out_release(void); /* re-ACK EP1 if ring has space */
void usbhs_cdc_rx_pump(void); /* drain held CDC RX remainder */

/* EP2 MSC IN path */
extern volatile uint8_t USBHS_Endp_Busy;
uint8_t USBHS_Endp_DataUp(uint8_t *pbuf, uint16_t len);

/* EP5 CDC IN path (EP4 RX feeds the cdc_echo.h ring) */
extern volatile uint8_t USBHS_CDC_Busy;
uint8_t USBHS_CDC_DataUp(uint8_t *pbuf, uint16_t len);

/* BOT reset recovery: MSC toggles DATA0, MSC halts cleared,
 * EP1 ring/staging flushed + ACK, EP2 NAK, busy cleared.
 * CDC endpoints untouched. */
void usbhs_msc_reset(void);

void usbhs_ep_stall(uint8_t ep_addr); /* 0x01/0x82/0x83/0x04/0x85 */
void usbhs_ep_nak_in(void);           /* EP2 IN -> NAK, busy = 0 */

/* Provided by parent (msc.c / main.c). */
void msc_on_bus_reset(void);
void msc_bot_reset(void);
void msc_on_clear_halt(uint8_t ep_addr); /* 0x01 or 0x82 only */
void Delay_Us(uint32_t n);

#endif /* USBHS_DEVICE_H */
