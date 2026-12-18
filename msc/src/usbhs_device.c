/* USBHS device driver for CH32V307 v3 single-cable composite
 * (CDC ACM interfaces 0-1 + MSC BOT interface 2).
 * Register sequences follow the CH32V30x reference manual /
 * vendor register definitions in ch32v30x_usb.h (USBHSD_TypeDef)
 * and the proven structure of our USBFS stack (v2.3): EP0
 * control state machine in the ISR, bulk IN copy-queued with
 * a busy flag. v3.5: EP1 bulk OUT packets are copied by the
 * ISR into an 8KB software ring (out_ring.h) and EP1 is
 * re-ACKed immediately (NAK only when the ring is full), so
 * USB receive overlaps SPI erase/program in msc_poll();
 * usbhs_out_pump() stages ring packets for the BOT layer.
 * Hardware double buffering (BUF_MODE) stays off: see
 * out_ring.h for why the SW ring is the reliable choice.
 * Endpoints: EP0 control, EP1 MSC bulk OUT, EP2 MSC bulk IN,
 * EP3 CDC interrupt IN (notification, always NAKed: we never
 * send SERIAL_STATE, same as the FS stack), EP4 CDC bulk OUT,
 * EP5 CDC bulk IN. Single-buffered DMA, manual data toggle
 * (no TOG_AUTO); interrupt EP3 needs no ENDP_TYPE bit (that
 * bit selects isochronous; bulk/interrupt share the SIE path,
 * the host polls per the descriptor bInterval).
 * RAM: DMA EP0 64 + EP1/EP2/EP4/EP5 512 each + EP3 16, CDC
 * RX ring 512 + 8, EP1 OUT ring 8KB + staging 512, ~64 B
 * state. (msc.c freed the ring space: rewrite table
 * 512->128 entries, sector cache 4->2.)
 */

#include "usbhs_device.h"
#include "usbhs_desc.h"
#include "ch32v30x.h"      /* USBHSD, RCC/GPIO/misc via conf */
#include "ch32v30x_usb.h"  /* register bit + request defines */
#include "string.h"        /* freestanding shim, impl in main.c */
#include "out_ring.h"      /* v3.5 EP1 OUT ring */

/* ---- exported state ---- */
volatile uint8_t USBHS_DevConfig;
volatile uint8_t USBHS_SpeedHigh;
volatile uint8_t USBHS_Endp_Busy;  /* EP2 MSC IN */
volatile uint8_t USBHS_CDC_Busy;   /* EP5 CDC IN */
__attribute__((aligned(4))) uint8_t usbhs_out_buf[512]; /* staging */
volatile uint8_t  usbhs_out_ready;
volatile uint16_t usbhs_out_len;
static out_ring_t ep1_ring;
volatile uint32_t usbhs_out_ring_peak; /* mirror of ep1_ring.peak */
/* Packet held in the EP1 DMA buffer because the ring was
 * full when it arrived (defensive: EP1 is NAKed while full,
 * so this should not happen; if it does, the packet is held
 * losslessly and pumped into the ring as space frees). */
static volatile uint8_t  ep1_pend;
static volatile uint16_t ep1_pend_len;
/* v3.6: bumped whenever the ISR discards IN state (bus
 * reset / SET_CONFIGURATION via endp_init, BOT reset,
 * stall, clear-halt of an IN endpoint). DataUp captures it
 * before the (unmasked) buffer copy and re-checks it with
 * the USBHS IRQ masked before arming TX: a reset/stall
 * landing during the copy must not let the main loop arm a
 * stale packet over the reset endpoint state. */
static volatile uint8_t usbhs_epoch;
volatile uint8_t cdc_rx_epoch; /* endp_init bumped; main.c
                                * checks before advancing
                                * cdc_rx_tail (see main.c) */

/* CDC echo ring + line state (moved here from the USBFS stack;
 * declarations in cdc_echo.h). Producer: EP4 ISR / drain.
 * Consumer: main loop via cdc_rx_tail. */
__attribute__((aligned(4))) volatile uint8_t cdc_rx_buf[CDC_ECHO_PACKETS][CDC_ECHO_PKT_LEN];
volatile uint8_t cdc_rx_len[CDC_ECHO_PACKETS];
volatile uint8_t cdc_rx_head, cdc_rx_tail;
volatile uint8_t cdc_dtr, cdc_banner_req;
static uint8_t cdc_line_coding[7] = {0x00,0xC2,0x01,0x00,0x00,0x00,0x08}; /* 115200 8N1 */

/* ---- DMA buffers ---- */
__attribute__((aligned(4))) static uint8_t ep1_rx_buf[512];
__attribute__((aligned(4))) static uint8_t ep0_buf[USBHS_EP0_SIZE];
__attribute__((aligned(4))) static uint8_t ep2_in_buf[512];
__attribute__((aligned(4))) static uint8_t ep3_buf[USBHS_CDC_INT_SIZE];
__attribute__((aligned(4))) static uint8_t ep4_buf[512];
__attribute__((aligned(4))) static uint8_t ep5_in_buf[512];

/* ---- EP0 control-transfer state ---- */
static const uint8_t *ep0_ptr;       /* next IN data byte */
static uint16_t ep0_remain;          /* IN data bytes left */
static uint8_t *ep0_out_ptr;         /* OUT capture target/NULL */
static uint16_t ep0_out_remain;      /* OUT data bytes expected */
static uint8_t  ep0_zlp;             /* owe a terminating ZLP */
static uint8_t  ep0_addr_pending;    /* apply DEV_AD after status */
static uint8_t  ep0_new_addr;
static uint8_t  ep0_small[2];        /* status/config/LUN replies */

/* ---- endpoint halt state (STALL response latched) ---- */
static volatile uint8_t ep1_halted;
static volatile uint8_t ep2_halted;
static volatile uint8_t ep3_halted;
static volatile uint8_t ep4_halted;
static volatile uint8_t ep5_halted;
/* IN chunking: parent always queues up to 512 B; at FS fallback
 * the ISR feeds it out in 64 B packets (busy until the last). */
static uint16_t ep2_remain;
static uint16_t ep2_off;
static uint16_t ep5_remain;
static uint16_t ep5_off;
/* EP4 remainder: bytes of the last ACKed packet that did not
 * fit the RX ring yet, still sitting in ep4_buf. While
 * ep4_pend_len != 0, EP4 stays NAKed (toggle already advanced
 * for the next packet), so the host retries instead of the
 * data being dropped; drained as ring slots free up. */
static uint16_t ep4_pend_off;
static uint16_t ep4_pend_len;

void USBHS_IRQHandler(void) __attribute__((interrupt("machine")));

/* Negotiated speed -> USBHS_SpeedHigh + bulk MAX_LEN.
 * SPEED_TYPE is only meaningful after bus-reset chirp, so this
 * is refreshed on bus reset, GET_DESCRIPTOR and
 * SET_CONFIGURATION rather than trusted once at init. */
static void apply_speed(void)
{
    uint16_t pkt;
    USBHS_SpeedHigh =
        ((USBHSD->SPEED_TYPE & USBHS_USB_SPEED_TYPE) ==
         USBHS_USB_SPEED_HIGH) ? 1u : 0u;
    pkt = USBHS_SpeedHigh ? (uint16_t)USBHS_HS_PACK_SIZE
                          : (uint16_t)USBHS_FS_PACK_SIZE;
    USBHSD->UEP1_MAX_LEN = pkt;
    USBHSD->UEP2_MAX_LEN = pkt;
    USBHSD->UEP3_MAX_LEN = USBHS_CDC_INT_SIZE;
    USBHSD->UEP4_MAX_LEN = pkt;
    USBHSD->UEP5_MAX_LEN = pkt;
}

/* Endpoint enables/DMA/toggles back to power-on state:
 * EP0 RX ACK, EP1/EP4 RX ACK (DATA0), EP2/EP3/EP5 TX NAK
 * (DATA0); halts, busy flags, CDC ring and DTR cleared.
 * Called on bus reset and SET_CONFIGURATION (and at init). */
static void endp_init(void)
{
    usbhs_epoch++;
    cdc_rx_epoch++;
    USBHSD->ENDP_CONFIG = USBHS_UEP0_T_EN | USBHS_UEP0_R_EN |
                          USBHS_UEP1_R_EN | USBHS_UEP2_T_EN |
                          USBHS_UEP3_T_EN | USBHS_UEP4_R_EN |
                          USBHS_UEP5_T_EN;
    USBHSD->ENDP_TYPE = 0;   /* bulk/interrupt (not isochronous) */
    USBHSD->BUF_MODE  = 0;   /* single buffer */
    USBHSD->UEP0_MAX_LEN = USBHS_EP0_SIZE;
    apply_speed();
    USBHSD->UEP0_DMA    = (uint32_t)ep0_buf;
    USBHSD->UEP1_RX_DMA = (uint32_t)ep1_rx_buf;
    USBHSD->UEP2_TX_DMA = (uint32_t)ep2_in_buf;
    USBHSD->UEP3_TX_DMA = (uint32_t)ep3_buf;
    USBHSD->UEP4_RX_DMA = (uint32_t)ep4_buf;
    USBHSD->UEP5_TX_DMA = (uint32_t)ep5_in_buf;
    USBHSD->UEP0_TX_LEN  = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP2_TX_LEN  = 0;
    USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP3_TX_LEN  = 0;
    USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP4_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP5_TX_LEN  = 0;
    USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHS_Endp_Busy = 0;
    USBHS_CDC_Busy = 0;
    ep2_remain = 0;
    ep5_remain = 0;
    ep4_pend_off = 0;
    ep4_pend_len = 0;
    ep1_halted = 0;
    ep2_halted = 0;
    ep3_halted = 0;
    ep4_halted = 0;
    ep5_halted = 0;
    ep1_ring.head = 0;
    ep1_ring.tail = 0;
    ep1_ring.peak = 0;
    usbhs_out_ring_peak = 0;
    ep1_pend = 0;
    ep1_pend_len = 0;
    usbhs_out_ready = 0;
    usbhs_out_len = 0;
    cdc_rx_head = 0;
    cdc_rx_tail = 0;
    cdc_dtr = 0;
    cdc_banner_req = 0;
}

/* Clock: identical writes to USBFS_RCC_Init()'s D8C path, which
 * the parent calls first; rewriting the same CFGR2 fields is a
 * no-op for the running PHY PLL, so the FS 48 MHz clock derived
 * from it is undisturbed. HSE is 8 MHz on this board
 * (HSE_VALUE; SYSCLK 96 MHz = HSE x12 in system_ch32v30x.c):
 * PLL pre-div2 gives the 4 MHz reference CKREF_4M selects.
 * The working FS CDC link already proves this PLL setting. */
void USBHS_RCC_Init(void)
{
    RCC_USBCLK48MConfig(RCC_USBCLK48MCLKSource_USBPHY);
    RCC_USBHSPLLCLKConfig(RCC_HSBHSPLLCLKSource_HSE);
    RCC_USBHSConfig(RCC_USBPLL_Div2);
    RCC_USBHSPLLCKREFCLKConfig(RCC_USBHSPLLCKREFCLK_4M);
    RCC_USBHSPHYPLLALIVEcmd(ENABLE);
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_USBHS, ENABLE);
}

void USBHS_Device_Init(void)
{
    /* No GPIO setup for PB6/PB7: the USBHS PHY owns the pins
     * once DEV_PU_EN is set (vendor examples configure none). */
    USBHSD->CONTROL = USBHS_UC_CLR_ALL | USBHS_UC_RESET_SIE;
    Delay_Us(10);
    USBHSD->CONTROL &= (uint8_t)~USBHS_UC_RESET_SIE;
    USBHSD->HOST_CTRL = USBHS_UH_PHY_SUSPENDM; /* keep PHY awake */
    USBHSD->CONTROL = USBHS_UC_DMA_EN | USBHS_UC_INT_BUSY |
                      USBHS_UC_SPEED_HIGH; /* chirp to HS, FS fallback */
    USBHSD->INT_EN = USBHS_UIE_SETUP_ACT | USBHS_UIE_TRANSFER |
                     USBHS_UIE_BUS_RST | USBHS_UIE_SUSPEND;
    USBHSD->DEV_AD = 0;
    USBHS_DevConfig = 0;
    endp_init();
    USBHSD->CONTROL |= USBHS_UC_DEV_PU_EN; /* attach to host */
    NVIC_EnableIRQ(USBHS_IRQn);
}

/* ---- CDC RX ring helpers ---- */

/* Push one <=64 B entry; 0 if the ring is full (one slot is
 * kept empty to tell full from empty, as in the FS stack). */
static uint8_t cdc_ring_push(const uint8_t *src, uint16_t len)
{
    uint8_t head = cdc_rx_head;
    uint8_t next = (uint8_t)((head + 1u) & (CDC_ECHO_PACKETS - 1));
    if (next == cdc_rx_tail)
        return 0;
    memcpy((void *)cdc_rx_buf[head], src, len);
    cdc_rx_len[head] = (uint8_t)len;
    cdc_rx_head = next; /* publish only after data+len are in */
    return 1;
}

/* Move the held EP4 remainder into the ring as far as space
 * allows; re-ACK EP4 once it is fully drained. Caller must
 * guarantee no concurrent drain (ISR, or main with IRQ off).
 * Reading cdc_rx_tail concurrently with the main loop is safe:
 * a stale value only defers the drain to the next attempt. */
static void cdc_rx_drain(void)
{
    while (ep4_pend_len != 0u) {
        uint16_t chunk = (ep4_pend_len > CDC_ECHO_PKT_LEN)
                             ? (uint16_t)CDC_ECHO_PKT_LEN
                             : ep4_pend_len;
        if (!cdc_ring_push(ep4_buf + ep4_pend_off, chunk))
            break;
        ep4_pend_off = (uint16_t)(ep4_pend_off + chunk);
        ep4_pend_len = (uint16_t)(ep4_pend_len - chunk);
    }
    if (ep4_pend_len == 0u && !ep4_halted && USBHS_DevConfig != 0u)
        USBHSD->UEP4_RX_CTRL =
            (uint8_t)((USBHSD->UEP4_RX_CTRL & USBHS_UEP_R_TOG_MASK) |
                      USBHS_UEP_R_RES_ACK);
}

/* Main-context drain: mask the USBHS IRQ so the EP5/EP4 ISR
 * cannot drain concurrently. The pend check first keeps the
 * common no-remainder path free of NVIC writes (and avoids
 * enabling the IRQ before USBHS_Device_Init() ever ran). */
void usbhs_cdc_rx_pump(void)
{
    if (ep4_pend_len == 0u)
        return;
    NVIC_DisableIRQ(USBHS_IRQn);
    cdc_rx_drain();
    NVIC_EnableIRQ(USBHS_IRQn);
}

/* ---- bulk transport helpers (parent-facing) ---- */

/* EP1 flow control: ACK only when the ring can take another
 * packet and no held packet is waiting. The RX_CTRL RMW is
 * IRQ-masked: unlike v3.4 (EP1 NAKed while a packet was
 * pending), EP1 is now ACKed while the main loop runs, so
 * the EP1 ISR can flip the toggle concurrently and an
 * unmasked RMW could revert it. Safe from ISR context too
 * (BOT reset path), same NVIC pattern as usbhs_cdc_rx_pump. */
static void ep1_ack_if_space(void)
{
    NVIC_DisableIRQ(USBHS_IRQn);
    if (!ep1_halted && !ep1_pend && !out_ring_full(&ep1_ring))
        USBHSD->UEP1_RX_CTRL =
            (uint8_t)((USBHSD->UEP1_RX_CTRL &
                       USBHS_UEP_R_TOG_MASK) |
                      USBHS_UEP_R_RES_ACK);
    NVIC_EnableIRQ(USBHS_IRQn);
}

/* v3.9 diagnostics for 'm' / watchdog log. */
uint32_t usbhs_out_ring_count(void)
{
    return out_ring_count(&ep1_ring);
}
uint32_t usbhs_ep1_state(void)
{
    return (ep1_pend ? 1u : 0u) | (ep1_halted ? 2u : 0u) |
           (usbhs_out_ready ? 4u : 0u);
}

void usbhs_out_release(void)
{
    usbhs_cdc_rx_pump(); /* msc_poll cadence also feeds CDC RX */
    ep1_ack_if_space();  /* no-op while halted/full/held */
}

/* Main loop: move the oldest ring packet into staging for
 * the BOT layer. Also drains a held DMA packet into the
 * ring first. The whole pop is IRQ-masked so an ISR flush
 * (stall/reset) cannot interleave it; the 512B word copy
 * masks the USBHS IRQ for ~1-3us, far below a microframe. */
void usbhs_out_pump(void)
{
    uint16_t len;
    if (usbhs_out_ready) return;      /* staging still owned */
    if (!ep1_pend && out_ring_count(&ep1_ring) == 0u)
        return;                       /* fast path, no masking */
    NVIC_DisableIRQ(USBHS_IRQn);
    if (ep1_pend && out_ring_push(&ep1_ring, ep1_rx_buf,
                                  ep1_pend_len))
        ep1_pend = 0;
    if (out_ring_pop(&ep1_ring, usbhs_out_buf, &len)) {
        usbhs_out_len = len;
        usbhs_out_ready = 1;          /* publish after copy */
    }
    usbhs_out_ring_peak = ep1_ring.peak;
    NVIC_EnableIRQ(USBHS_IRQn);
    ep1_ack_if_space();               /* a slot just freed */
}

/* Main loop: drop queued/staged OUT packets (BOT abort
 * after a transfer timeout) so stale data-phase packets are
 * not mistaken for the next CBW. IRQ-masked vs the ISR. */
void usbhs_out_flush(void)
{
    NVIC_DisableIRQ(USBHS_IRQn);
    out_ring_flush(&ep1_ring);
    ep1_pend = 0;
    usbhs_out_ready = 0;
    usbhs_out_len = 0;
    NVIC_EnableIRQ(USBHS_IRQn);
    ep1_ack_if_space();
}

uint8_t USBHS_Endp_DataUp(uint8_t *pbuf, uint16_t len)
{
    uint8_t epoch = usbhs_epoch;
    if (USBHS_Endp_Busy || ep2_halted || len > 512u ||
        (len != 0u && pbuf == (uint8_t *)0))
        return 1;
    if (len != 0u)
        memcpy(ep2_in_buf, pbuf, len);
    NVIC_DisableIRQ(USBHS_IRQn);
    if (epoch != usbhs_epoch || USBHS_Endp_Busy || ep2_halted) {
        NVIC_EnableIRQ(USBHS_IRQn);
        return 1;             /* reset/stall during copy */
    }
    USBHS_Endp_Busy = 1;
    ep2_off = USBHS_SpeedHigh ? len
              : (len > USBHS_FS_PACK_SIZE ? (uint16_t)USBHS_FS_PACK_SIZE
                                          : len);
    ep2_remain = (uint16_t)(len - ep2_off);
    USBHSD->UEP2_TX_DMA = (uint32_t)ep2_in_buf;
    USBHSD->UEP2_TX_LEN = ep2_off; /* len 0 queues a ZLP */
    USBHSD->UEP2_TX_CTRL =
        (uint8_t)((USBHSD->UEP2_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                  USBHS_UEP_T_RES_ACK);
    NVIC_EnableIRQ(USBHS_IRQn);
    return 0;
}

uint8_t USBHS_CDC_DataUp(uint8_t *pbuf, uint16_t len)
{
    /* Main echoes/logs right after consuming RX entries, so
     * this is the natural point to refill the ring from a
     * held EP4 remainder. */
    usbhs_cdc_rx_pump();
    {
        uint8_t epoch = usbhs_epoch;
        if (USBHS_CDC_Busy || ep5_halted || len > 512u ||
            USBHS_DevConfig == 0u ||
            (len != 0u && pbuf == (uint8_t *)0))
            return 1;
        if (len != 0u)
            memcpy(ep5_in_buf, pbuf, len);
        NVIC_DisableIRQ(USBHS_IRQn);
        if (epoch != usbhs_epoch || USBHS_CDC_Busy ||
            ep5_halted || USBHS_DevConfig == 0u) {
            NVIC_EnableIRQ(USBHS_IRQn);
            return 1;         /* reset/stall during copy;
                               * cdc_send retries */
        }
    }
    USBHS_CDC_Busy = 1;
    ep5_off = USBHS_SpeedHigh ? len
              : (len > USBHS_FS_PACK_SIZE ? (uint16_t)USBHS_FS_PACK_SIZE
                                          : len);
    ep5_remain = (uint16_t)(len - ep5_off);
    USBHSD->UEP5_TX_DMA = (uint32_t)ep5_in_buf;
    USBHSD->UEP5_TX_LEN = ep5_off; /* len 0 queues a ZLP */
    USBHSD->UEP5_TX_CTRL =
        (uint8_t)((USBHSD->UEP5_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                  USBHS_UEP_T_RES_ACK);
    NVIC_EnableIRQ(USBHS_IRQn);
    return 0;
}

void usbhs_msc_reset(void)
{
    usbhs_epoch++;
    ep1_halted = 0;
    ep2_halted = 0;
    /* Queued OUT packets belong to the aborted transfer;
     * the host restarts from a fresh CBW after BOT reset. */
    out_ring_flush(&ep1_ring);
    ep1_pend = 0;
    usbhs_out_ready = 0;
    usbhs_out_len = 0;
    USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_ACK; /* toggle DATA0 */
    USBHSD->UEP2_TX_LEN  = 0;
    USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK; /* toggle DATA0 */
    USBHS_Endp_Busy = 0;
    ep2_remain = 0;
    /* CDC endpoints are a separate function: BOT reset must
     * not disturb them. usbhs_out_ready is the BOT layer's;
     * it clears it in msc_bot_reset(), which runs after this
     * on class 0xFF. */
}

void usbhs_ep_stall(uint8_t ep_addr)
{
    usbhs_epoch++;
    switch (ep_addr) {
    case USBHS_EP_OUT_ADDR:
        ep1_halted = 1;
        /* Discard queued OUT data: recovery is clear-halt /
         * BOT reset, after which the host resends from CBW. */
        out_ring_flush(&ep1_ring);
        ep1_pend = 0;
        usbhs_out_ready = 0;
        usbhs_out_len = 0;
        USBHSD->UEP1_RX_CTRL =
            (uint8_t)((USBHSD->UEP1_RX_CTRL & USBHS_UEP_R_TOG_MASK) |
                      USBHS_UEP_R_RES_STALL);
        break;
    case USBHS_EP_IN_ADDR:
        ep2_halted = 1;
        USBHSD->UEP2_TX_CTRL =
            (uint8_t)((USBHSD->UEP2_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                      USBHS_UEP_T_RES_STALL);
        USBHS_Endp_Busy = 0; /* queued packet is discarded */
        ep2_remain = 0;
        break;
    case USBHS_CDC_EP_INT_ADDR:
        ep3_halted = 1;
        USBHSD->UEP3_TX_CTRL =
            (uint8_t)((USBHSD->UEP3_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                      USBHS_UEP_T_RES_STALL);
        break;
    case USBHS_CDC_EP_OUT_ADDR:
        ep4_halted = 1;
        USBHSD->UEP4_RX_CTRL =
            (uint8_t)((USBHSD->UEP4_RX_CTRL & USBHS_UEP_R_TOG_MASK) |
                      USBHS_UEP_R_RES_STALL);
        /* held remainder is kept; CLEAR_FEATURE drains it */
        break;
    case USBHS_CDC_EP_IN_ADDR:
        ep5_halted = 1;
        USBHSD->UEP5_TX_CTRL =
            (uint8_t)((USBHSD->UEP5_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                      USBHS_UEP_T_RES_STALL);
        USBHS_CDC_Busy = 0; /* queued packet is discarded */
        ep5_remain = 0;
        break;
    default:
        break;
    }
}

void usbhs_ep_nak_in(void)
{
    USBHSD->UEP2_TX_CTRL =
        (uint8_t)((USBHSD->UEP2_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                  USBHS_UEP_T_RES_NAK);
    USBHS_Endp_Busy = 0;
    ep2_remain = 0;
}

/* ---- EP0 helpers ---- */

static void ep0_stall(void)
{
    ep0_remain = 0;
    ep0_out_ptr = (uint8_t *)0;
    ep0_out_remain = 0;
    ep0_zlp = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_STALL;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_STALL;
}

/* Arm first IN data packet (DATA1); rest follows in EP0 IN ISR.
 * The 106 B config descriptor needs the multi-packet path
 * (64 + 42); the terminating-ZLP case is kept correct too. */
static void ep0_send(const uint8_t *ptr, uint16_t total, uint16_t wlen)
{
    uint16_t chunk;
    if (total > wlen) total = wlen;
    chunk = (total > USBHS_EP0_SIZE) ? (uint16_t)USBHS_EP0_SIZE : total;
    if (chunk != 0u)
        memcpy(ep0_buf, ptr, chunk);
    ep0_ptr = ptr + chunk;
    ep0_remain = (uint16_t)(total - chunk);
    ep0_zlp = (total != 0u && total < wlen &&
               (total % USBHS_EP0_SIZE) == 0u) ? 1u : 0u;
    ep0_out_ptr = (uint8_t *)0;
    ep0_out_remain = 0;
    USBHSD->UEP0_TX_LEN  = chunk;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_NAK;
}

static void ep0_no_data(void) /* status stage: IN ZLP, DATA1 */
{
    ep0_remain = 0;
    ep0_out_ptr = (uint8_t *)0;
    ep0_out_remain = 0;
    ep0_zlp = 0;
    USBHSD->UEP0_TX_LEN  = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_NAK;
}

/* OUT data stage, then status. dst NULL discards (the old
 * behavior); SET_LINE_CODING captures into cdc_line_coding. */
static void ep0_recv(uint8_t *dst, uint16_t wlen)
{
    ep0_remain = 0;
    ep0_zlp = 0;
    ep0_out_ptr = dst;
    ep0_out_remain = wlen;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
}

static void ep0_in_complete(void)
{
    if (ep0_addr_pending) { /* SET_ADDRESS applies after status */
        USBHSD->DEV_AD = ep0_new_addr;
        ep0_addr_pending = 0;
    }
    if (ep0_remain != 0u) {
        uint16_t chunk = (ep0_remain > USBHS_EP0_SIZE)
                             ? (uint16_t)USBHS_EP0_SIZE : ep0_remain;
        memcpy(ep0_buf, ep0_ptr, chunk);
        ep0_ptr += chunk;
        ep0_remain = (uint16_t)(ep0_remain - chunk);
        USBHSD->UEP0_TX_LEN = chunk;
        USBHSD->UEP0_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1; /* stays ACK */
    } else if (ep0_zlp) {
        ep0_zlp = 0;
        USBHSD->UEP0_TX_LEN = 0;
        USBHSD->UEP0_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
    } else {
        /* data/status done: arm OUT status stage (DATA1) */
        USBHSD->UEP0_TX_CTRL =
            (uint8_t)((USBHSD->UEP0_TX_CTRL & USBHS_UEP_T_TOG_MASK) |
                      USBHS_UEP_T_RES_NAK);
        USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
    }
}

static void ep0_out_complete(void)
{
    if (ep0_out_remain != 0u) {
        uint16_t len = USBHSD->RX_LEN;
        if (len > ep0_out_remain) len = ep0_out_remain;
        if (ep0_out_ptr != (uint8_t *)0 && len != 0u) {
            memcpy(ep0_out_ptr, ep0_buf, len);
            ep0_out_ptr += len;
        }
        ep0_out_remain = (uint16_t)(ep0_out_remain - len);
        if (ep0_out_remain == 0u) {
            ep0_out_ptr = (uint8_t *)0;
            USBHSD->UEP0_TX_LEN  = 0;
            USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 |
                                   USBHS_UEP_T_RES_ACK;
            USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 |
                                   USBHS_UEP_R_RES_NAK;
        } else {
            USBHSD->UEP0_RX_CTRL ^= USBHS_UEP_R_TOG_DATA1; /* stays ACK */
        }
    }
    /* else: status-stage ZLP of an IN/no-data request; nothing
     * to do, next SETUP is always accepted by the SIE. */
}

/* ---- SETUP packet handling ---- */

static void handle_setup(void)
{
    /* Setup packet sits at the start of the EP0 DMA buffer. */
    uint8_t  req_type = ep0_buf[0];
    uint8_t  req      = ep0_buf[1];
    uint16_t wvalue   = (uint16_t)(ep0_buf[2] | (ep0_buf[3] << 8));
    uint16_t windex   = (uint16_t)(ep0_buf[4] | (ep0_buf[5] << 8));
    uint16_t wlen     = (uint16_t)(ep0_buf[6] | (ep0_buf[7] << 8));
    uint8_t  recip    = (uint8_t)(req_type & USB_REQ_RECIP_MASK);
    uint8_t  iface    = (uint8_t)(windex & 0xFFu);
    const uint8_t *resp = (const uint8_t *)0;
    uint16_t resp_len = 0;
    uint8_t *recv_buf = (uint8_t *)0; /* OUT capture target */
    uint8_t  stall = 0;

    ep0_addr_pending = 0;

    if ((req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS) {
        /* Class requests are interface-recipient and routed by
         * wIndex: CDC ACM on interface 0, MSC BOT on 2. A CDC
         * request to the MSC interface (or vice versa) stalls. */
        if (recip != USB_REQ_RECIP_INTERF) {
            stall = 1;
        } else if (iface == USBHS_IF_CDC_CTRL) {
            switch (req) {
            case CDC_SET_LINE_CODING: /* 0x20, 7 B OUT data */
                if ((req_type & USB_REQ_TYP_IN) || wlen != 7u)
                    stall = 1;
                else
                    recv_buf = cdc_line_coding;
                break;
            case CDC_GET_LINE_CODING: /* 0x21, 7 B IN data */
                if (!(req_type & USB_REQ_TYP_IN)) {
                    stall = 1;
                } else {
                    resp = cdc_line_coding;
                    resp_len = 7;
                }
                break;
            case CDC_SET_LINE_CTLSTE: /* 0x22, wValue bit0 = DTR */
                if ((req_type & USB_REQ_TYP_IN) || wlen != 0u) {
                    stall = 1;
                } else {
                    if ((wvalue & 0x01u) && !cdc_dtr)
                        cdc_banner_req = 1; /* once per assert */
                    cdc_dtr = (uint8_t)(wvalue & 0x01u);
                }
                break;
            case CDC_SEND_BREAK: /* 0x23, accept and ignore */
                if ((req_type & USB_REQ_TYP_IN) || wlen != 0u)
                    stall = 1;
                break;
            default:
                stall = 1;
                break;
            }
        } else if (iface == USBHS_IF_MSC) {
            if (req == 0xFEu && (req_type & USB_REQ_TYP_IN)) {
                ep0_small[0] = 0; /* Get Max LUN: LUN 0 only */
                resp = ep0_small;
                resp_len = 1;
            } else if (req == 0xFFu && !(req_type & USB_REQ_TYP_IN) &&
                       wlen == 0u) {
                /* Bulk-Only Mass Storage Reset: MSC endpoint
                 * toggles and halts first, then let the BOT
                 * layer reset state (it re-ACKs EP1 / NAKs
                 * EP2). Status ZLP is armed after the callback,
                 * so the host cannot send a CBW into the reset
                 * window. CDC endpoints are untouched. */
                usbhs_msc_reset();
                msc_bot_reset();
            } else {
                stall = 1;
            }
        } else {
            stall = 1; /* CDC data interface takes no requests */
        }
    } else if ((req_type & USB_REQ_TYP_MASK) != USB_REQ_TYP_STANDARD) {
        stall = 1; /* vendor/reserved: unsupported */
    } else {
        switch (req) {
        case USB_GET_DESCRIPTOR:
            apply_speed();
            switch ((uint8_t)(wvalue >> 8)) {
            case USB_DESCR_TYP_DEVICE:
                resp = USBHS_DevDescr;
                resp_len = USBHS_DEV_DESC_LEN;
                break;
            case USB_DESCR_TYP_CONFIG:
                if (USBHS_SpeedHigh) {
                    resp = USBHS_CfgDescr_HS;
                    resp_len = USBHS_CFG_HS_DESC_LEN;
                } else {
                    resp = USBHS_CfgDescr_FS;
                    resp_len = USBHS_CFG_FS_DESC_LEN;
                }
                break;
            case USB_DESCR_TYP_SPEED: /* other-speed config */
                if (USBHS_SpeedHigh) {
                    resp = USBHS_OtherSpeed_HS;
                    resp_len = USBHS_CFG_FS_DESC_LEN;
                } else {
                    resp = USBHS_OtherSpeed_FS;
                    resp_len = USBHS_CFG_HS_DESC_LEN;
                }
                break;
            case USB_DESCR_TYP_QUALIF:
                resp = USBHS_QualifierDescr;
                resp_len = USBHS_QUALIFIER_DESC_LEN;
                break;
            case USB_DESCR_TYP_STRING:
                switch ((uint8_t)(wvalue & 0xFFu)) {
                case 0: resp = USBHS_LangDescr;
                        resp_len = USBHS_LANG_DESC_LEN; break;
                case 1: resp = USBHS_ManuInfo;
                        resp_len = USBHS_MANU_DESC_LEN; break;
                case 2: resp = USBHS_ProdInfo;
                        resp_len = USBHS_PROD_DESC_LEN; break;
                case 3: resp = USBHS_SerNumInfo;
                        resp_len = USBHS_SN_DESC_LEN; break;
                default: stall = 1; break;
                }
                break;
            default: /* incl. BOS: bcdUSB 2.00 device, stall */
                stall = 1;
                break;
            }
            break;

        case USB_SET_ADDRESS:
            ep0_new_addr = (uint8_t)(wvalue & USBHS_MASK_USB_ADDR);
            ep0_addr_pending = 1;
            break;

        case USB_GET_CONFIGURATION:
            ep0_small[0] = USBHS_DevConfig;
            resp = ep0_small;
            resp_len = 1;
            break;

        case USB_SET_CONFIGURATION:
            if ((wvalue & 0xFFu) > 1u) {
                stall = 1;
                break;
            }
            USBHS_DevConfig = (uint8_t)(wvalue & 0xFFu);
            endp_init(); /* toggles DATA0, halts/busy/ring/DTR cleared */
            if (USBHS_DevConfig == 0u) {
                USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_NAK;
                USBHSD->UEP4_RX_CTRL = USBHS_UEP_R_RES_NAK;
            }
            msc_on_bus_reset(); /* BOT layer back to idle */
            break;

        case USB_GET_INTERFACE:
            if (iface > USBHS_IF_MSC) {
                stall = 1;
                break;
            }
            ep0_small[0] = 0; /* only alternate setting 0 */
            resp = ep0_small;
            resp_len = 1;
            break;

        case USB_SET_INTERFACE:
            if (iface > USBHS_IF_MSC || (wvalue & 0xFFu) != 0u)
                stall = 1; /* only alt 0 */
            break;

        case USB_GET_STATUS:
            ep0_small[0] = 0; /* bus-powered, no remote wakeup */
            ep0_small[1] = 0;
            if (recip == USB_REQ_RECIP_ENDP) {
                switch ((uint8_t)(windex & 0xFFu)) {
                case USBHS_EP_OUT_ADDR:
                    ep0_small[0] = ep1_halted ? 1u : 0u;
                    break;
                case USBHS_EP_IN_ADDR:
                    ep0_small[0] = ep2_halted ? 1u : 0u;
                    break;
                case USBHS_CDC_EP_INT_ADDR:
                    ep0_small[0] = ep3_halted ? 1u : 0u;
                    break;
                case USBHS_CDC_EP_OUT_ADDR:
                    ep0_small[0] = ep4_halted ? 1u : 0u;
                    break;
                case USBHS_CDC_EP_IN_ADDR:
                    ep0_small[0] = ep5_halted ? 1u : 0u;
                    break;
                case 0x00u:
                case 0x80u:
                    break; /* EP0 never halted */
                default:
                    stall = 1;
                    break;
                }
            } else if (recip == USB_REQ_RECIP_INTERF) {
                if (iface > USBHS_IF_MSC) stall = 1;
            } else if (recip != USB_REQ_RECIP_DEVICE) {
                stall = 1;
            }
            resp = ep0_small;
            resp_len = 2;
            break;

        case USB_CLEAR_FEATURE:
            if (recip == USB_REQ_RECIP_DEVICE) {
                if ((wvalue & 0xFFu) != USB_REQ_FEAT_REMOTE_WAKEUP)
                    stall = 1; /* RW not advertised; accept clear */
            } else if (recip == USB_REQ_RECIP_ENDP &&
                       (wvalue & 0xFFu) == USB_REQ_FEAT_ENDP_HALT) {
                /* Toggle back to DATA0 on every clear-halt;
                 * msc_on_clear_halt fires for MSC EPs only. */
                switch ((uint8_t)(windex & 0xFFu)) {
                case USBHS_EP_OUT_ADDR:
                    ep1_halted = 0;
                    out_ring_flush(&ep1_ring);
                    ep1_pend = 0;
                    usbhs_out_ready = 0;
                    usbhs_out_len = 0;
                    USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_ACK;
                    msc_on_clear_halt(USBHS_EP_OUT_ADDR);
                    break;
                case USBHS_EP_IN_ADDR:
                    usbhs_epoch++;
                    ep2_halted = 0;
                    USBHSD->UEP2_TX_LEN  = 0;
                    USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK;
                    USBHS_Endp_Busy = 0;
                    ep2_remain = 0;
                    msc_on_clear_halt(USBHS_EP_IN_ADDR);
                    break;
                case USBHS_CDC_EP_INT_ADDR:
                    ep3_halted = 0;
                    USBHSD->UEP3_TX_LEN  = 0;
                    USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK;
                    break;
                case USBHS_CDC_EP_OUT_ADDR:
                    ep4_halted = 0;
                    /* DATA0; NAK while a remainder is held,
                     * drain re-ACKs (keeping DATA0) once the
                     * ring has taken it all. */
                    USBHSD->UEP4_RX_CTRL = (ep4_pend_len != 0u)
                        ? USBHS_UEP_R_RES_NAK : USBHS_UEP_R_RES_ACK;
                    cdc_rx_drain();
                    break;
                case USBHS_CDC_EP_IN_ADDR:
                    usbhs_epoch++;
                    ep5_halted = 0;
                    USBHSD->UEP5_TX_LEN  = 0;
                    USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;
                    USBHS_CDC_Busy = 0;
                    ep5_remain = 0;
                    break;
                case 0x00u:
                case 0x80u:
                    break;
                default:
                    stall = 1;
                    break;
                }
            } else {
                stall = 1;
            }
            break;

        case USB_SET_FEATURE:
            if (recip == USB_REQ_RECIP_ENDP &&
                (wvalue & 0xFFu) == USB_REQ_FEAT_ENDP_HALT) {
                switch ((uint8_t)(windex & 0xFFu)) {
                case USBHS_EP_OUT_ADDR:
                case USBHS_EP_IN_ADDR:
                case USBHS_CDC_EP_INT_ADDR:
                case USBHS_CDC_EP_OUT_ADDR:
                case USBHS_CDC_EP_IN_ADDR:
                    usbhs_ep_stall((uint8_t)(windex & 0xFFu));
                    break;
                default:
                    stall = 1;
                    break;
                }
            } else {
                /* remote wakeup / test mode not supported */
                stall = 1;
            }
            break;

        default:
            stall = 1;
            break;
        }
    }

    if (stall) {
        ep0_addr_pending = 0;
        ep0_stall();
    } else if (req_type & USB_REQ_TYP_IN) {
        ep0_send(resp, resp_len, wlen);
    } else if (wlen != 0u) {
        ep0_recv(recv_buf, wlen);
    } else {
        ep0_no_data();
    }
}

/* ---- interrupt handler (vector name from startup file) ---- */

void USBHS_IRQHandler(void)
{
    uint8_t intflag = USBHSD->INT_FG;
    uint8_t intst   = USBHSD->INT_ST;

    if (intflag & USBHS_UIF_TRANSFER) {
        switch (intst & (USBHS_UIS_TOKEN_MASK | USBHS_UIS_ENDP_MASK)) {
        case USBHS_UIS_TOKEN_IN | 0x00u: /* EP0 IN */
            ep0_in_complete();
            break;
        case USBHS_UIS_TOKEN_IN | 0x02u: /* EP2 IN (MSC) */
            USBHSD->UEP2_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
            if (ep2_remain != 0u) {
                /* FS fallback: next 64 B chunk of the queued
                 * 512 B; busy stays set until the last chunk */
                uint16_t chunk = (ep2_remain > USBHS_FS_PACK_SIZE)
                    ? (uint16_t)USBHS_FS_PACK_SIZE : ep2_remain;
                USBHSD->UEP2_TX_DMA = (uint32_t)(ep2_in_buf + ep2_off);
                USBHSD->UEP2_TX_LEN = chunk;
                ep2_off = (uint16_t)(ep2_off + chunk);
                ep2_remain = (uint16_t)(ep2_remain - chunk);
                USBHSD->UEP2_TX_CTRL =
                    (uint8_t)((USBHSD->UEP2_TX_CTRL &
                               ~USBHS_UEP_T_RES_MASK) |
                              USBHS_UEP_T_RES_ACK);
            } else {
                USBHSD->UEP2_TX_CTRL =
                    (uint8_t)((USBHSD->UEP2_TX_CTRL &
                               ~USBHS_UEP_T_RES_MASK) |
                              USBHS_UEP_T_RES_NAK);
                USBHS_Endp_Busy = 0;
            }
            break;
        case USBHS_UIS_TOKEN_IN | 0x03u: /* EP3 IN (CDC notify) */
            /* We never queue notifications, so this should not
             * fire; if it does, advance toggle and stay NAKed. */
            USBHSD->UEP3_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
            USBHSD->UEP3_TX_CTRL =
                (uint8_t)((USBHSD->UEP3_TX_CTRL &
                           ~USBHS_UEP_T_RES_MASK) |
                          USBHS_UEP_T_RES_NAK);
            break;
        case USBHS_UIS_TOKEN_IN | 0x05u: /* EP5 IN (CDC TX) */
            USBHSD->UEP5_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
            if (ep5_remain != 0u) {
                /* FS fallback chunking, same as EP2 */
                uint16_t chunk = (ep5_remain > USBHS_FS_PACK_SIZE)
                    ? (uint16_t)USBHS_FS_PACK_SIZE : ep5_remain;
                USBHSD->UEP5_TX_DMA = (uint32_t)(ep5_in_buf + ep5_off);
                USBHSD->UEP5_TX_LEN = chunk;
                ep5_off = (uint16_t)(ep5_off + chunk);
                ep5_remain = (uint16_t)(ep5_remain - chunk);
                USBHSD->UEP5_TX_CTRL =
                    (uint8_t)((USBHSD->UEP5_TX_CTRL &
                               ~USBHS_UEP_T_RES_MASK) |
                              USBHS_UEP_T_RES_ACK);
            } else {
                USBHSD->UEP5_TX_CTRL =
                    (uint8_t)((USBHSD->UEP5_TX_CTRL &
                               ~USBHS_UEP_T_RES_MASK) |
                              USBHS_UEP_T_RES_NAK);
                USBHS_CDC_Busy = 0;
            }
            /* Echo TX completing implies the main loop has
             * been consuming RX; refill the ring if a held
             * EP4 remainder is waiting. */
            cdc_rx_drain();
            break;
        case USBHS_UIS_TOKEN_OUT | 0x00u: /* EP0 OUT */
            if (intst & USBHS_UIS_TOG_OK)
                ep0_out_complete();
            break;
        case USBHS_UIS_TOKEN_OUT | 0x01u: /* EP1 OUT (MSC) */
            if (intst & USBHS_UIS_TOG_OK) {
                uint16_t len = USBHSD->RX_LEN;
                if (len > 512u) len = 512u;
                /* Advance toggle, copy into the ring, and
                 * re-ACK immediately so the host keeps
                 * streaming while msc_poll() erases/programs.
                 * NAK only when the ring is full (or a held
                 * packet is waiting); the main loop re-ACKs
                 * as slots free. If the ring was already full
                 * (should not happen: EP1 was NAKed), hold
                 * the packet in the DMA buffer losslessly. */
                USBHSD->UEP1_RX_CTRL ^= USBHS_UEP_R_TOG_DATA1;
                if (ep1_pend ||
                    !out_ring_push(&ep1_ring, ep1_rx_buf, len)) {
                    ep1_pend = 1;
                    ep1_pend_len = len;
                }
                usbhs_out_ring_peak = ep1_ring.peak;
                USBHSD->UEP1_RX_CTRL =
                    (uint8_t)((USBHSD->UEP1_RX_CTRL &
                               USBHS_UEP_R_TOG_MASK) |
                              (ep1_halted ? USBHS_UEP_R_RES_STALL
                               : ep1_pend ||
                                 out_ring_full(&ep1_ring)
                                   ? USBHS_UEP_R_RES_NAK
                                   : USBHS_UEP_R_RES_ACK));
            }
            /* toggle mismatch = duplicate retransmit; the SIE
             * already ACKed it, drop it and keep expecting the
             * same toggle */
            break;
        case USBHS_UIS_TOKEN_OUT | 0x04u: /* EP4 OUT (CDC RX) */
            if (intst & USBHS_UIS_TOG_OK) {
                uint16_t len = USBHSD->RX_LEN;
                uint16_t off = 0;
                if (len > 512u) len = 512u;
                /* advance toggle for the next packet first;
                 * the DMA buffer is ours until we re-ACK */
                USBHSD->UEP4_RX_CTRL ^= USBHS_UEP_R_TOG_DATA1;
                /* Split into 64 B ring entries. A full 512 B
                 * packet needs 8 entries but the ring holds 7
                 * usable, so the tail can remain held in
                 * ep4_buf with EP4 NAKed until the main loop
                 * frees slots (cdc_rx_drain). ZLPs (len 0)
                 * are not ringed. */
                while (off < len) {
                    uint16_t chunk = (uint16_t)(len - off);
                    if (chunk > CDC_ECHO_PKT_LEN)
                        chunk = CDC_ECHO_PKT_LEN;
                    if (!cdc_ring_push(ep4_buf + off, chunk))
                        break;
                    off = (uint16_t)(off + chunk);
                }
                ep4_pend_off = off;
                ep4_pend_len = (uint16_t)(len - off);
                USBHSD->UEP4_RX_CTRL =
                    (uint8_t)((USBHSD->UEP4_RX_CTRL &
                               USBHS_UEP_R_TOG_MASK) |
                              (ep4_halted ? USBHS_UEP_R_RES_STALL
                               : ep4_pend_len != 0u
                                   ? USBHS_UEP_R_RES_NAK
                                   : USBHS_UEP_R_RES_ACK));
            }
            /* toggle mismatch = duplicate retransmit; drop it
             * and keep expecting the same toggle */
            break;
        default: /* SOF and anything else: ignore */
            break;
        }
        USBHSD->INT_FG = USBHS_UIF_TRANSFER;
    } else if (intflag & USBHS_UIF_SETUP_ACT) {
        USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_NAK;
        USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_NAK;
        handle_setup();
        USBHSD->INT_FG = USBHS_UIF_SETUP_ACT;
    } else if (intflag & USBHS_UIF_BUS_RST) {
        USBHS_DevConfig = 0;
        USBHSD->DEV_AD = 0;
        ep0_addr_pending = 0;
        ep0_remain = 0;
        ep0_out_ptr = (uint8_t *)0;
        ep0_out_remain = 0;
        ep0_zlp = 0;
        endp_init(); /* also refreshes speed/MAX_LEN, clears CDC */
        msc_on_bus_reset();
        USBHSD->INT_FG = USBHS_UIF_BUS_RST;
    } else if (intflag & USBHS_UIF_SUSPEND) {
        USBHSD->INT_FG = USBHS_UIF_SUSPEND;
        /* No remote wakeup advertised; nothing to do. PHY stays
         * alive via PHY_SUSPENDM, resume is handled by the SIE. */
    } else {
        USBHSD->INT_FG = intflag;
    }
}
