/* v3.5 EP1 OUT software ping-pong ring (SPSC).
 *
 * Why not the hardware double buffer (BUF_MODE)? The EVT
 * CH372Device_Double_Buffering example shows the semantics:
 * BUF_MODE bit per endpoint, second buffer addressed through
 * the opposite-direction DMA register (EP1: RX_DMA=buf0,
 * TX_DMA=buf1), buffer selected by the DATA toggle, one
 * shared TX_LEN. But that example still copies every packet
 * out in the ISR and couples its NAK decision to the paired
 * TX endpoint; it never leaves packets queued, and shows no
 * clear-halt / BOT-reset / FS-fallback handling. The EVT
 * MSC_U-Disk example does not enable BUF_MODE at all. HW
 * double buffering would only cover ISR latency (one extra
 * packet); the stall that matters is the main loop sitting
 * in a 64KB erase (~0.28s) or page program, during which
 * the ISR runs fine. So v3.5 keeps BUF_MODE=0 (the proven
 * single-buffer path) and queues packets in this ring:
 * ISR copies each 512B packet in and immediately re-ACKs
 * EP1; EP1 is NAKed only when the ring is full. The main
 * loop drains the ring into flash programming, so USB
 * receive overlaps SPI erase/program.
 *
 * Ownership: head is written only by the producer (ISR),
 * tail only by the consumer (main loop); both are monotonic
 * counters, occupancy = head - tail, slot = counter & 15.
 * All 16 slots are usable. Flush (tail = head) is done by
 * the ISR on stall/reset; the consumer masks the USBHS IRQ
 * around its pop so a flush cannot interleave a pop.
 * Header-only so the host tests exercise the exact code. */
#ifndef OUT_RING_H
#define OUT_RING_H
#include <stdint.h>

#define OUT_RING_SLOTS 16u            /* 16 x 512B = 8KB */
#define OUT_RING_PKT   512u

typedef struct {
    __attribute__((aligned(4))) uint8_t data[OUT_RING_SLOTS][OUT_RING_PKT];
    uint16_t len[OUT_RING_SLOTS];
    volatile uint32_t head;           /* producer (ISR) */
    volatile uint32_t tail;           /* consumer (main) */
    volatile uint32_t peak;           /* max occupancy seen */
} out_ring_t;

static inline uint32_t out_ring_count(const out_ring_t *r)
{
    return r->head - r->tail;
}
static inline int out_ring_full(const out_ring_t *r)
{
    return out_ring_count(r) >= OUT_RING_SLOTS;
}

/* Word copy; src/dst are 4-aligned 512B buffers, so reading
 * the padding words past a short packet (CBW 31B, FS 64B)
 * stays inside both buffers. */
static inline void out_ring_copy(uint8_t *dst, const uint8_t *src,
                                 uint16_t len)
{
    uint32_t *d = (uint32_t *)dst;
    const uint32_t *s = (const uint32_t *)src;
    uint32_t words = ((uint32_t)len + 3u) >> 2;
    while (words--) *d++ = *s++;
}

/* Producer (ISR): queue one packet. Returns 1 if queued,
 * 0 if full (caller must NAK and hold the packet). The slot
 * data+len are written before head is published. */
static inline int out_ring_push(out_ring_t *r, const uint8_t *src,
                                uint16_t len)
{
    uint32_t head = r->head;
    uint32_t occ;
    if (head - r->tail >= OUT_RING_SLOTS) return 0;
    if (len > OUT_RING_PKT) len = OUT_RING_PKT;
    out_ring_copy(r->data[head & (OUT_RING_SLOTS - 1u)], src, len);
    r->len[head & (OUT_RING_SLOTS - 1u)] = len;
    r->head = head + 1u;              /* publish */
    occ = head + 1u - r->tail;
    if (occ > r->peak) r->peak = occ;
    return 1;
}

/* Consumer (main): dequeue one packet into dst (512B).
 * Returns 1 if a packet was taken. Caller masks the USBHS
 * IRQ around this so an ISR flush cannot interleave. */
static inline int out_ring_pop(out_ring_t *r, uint8_t *dst,
                               uint16_t *len_out)
{
    uint32_t tail = r->tail;
    uint16_t len;
    if (r->head == tail) return 0;
    len = r->len[tail & (OUT_RING_SLOTS - 1u)];
    out_ring_copy(dst, r->data[tail & (OUT_RING_SLOTS - 1u)], len);
    *len_out = len;
    r->tail = tail + 1u;              /* publish after copy */
    return 1;
}

/* Drop all queued packets (stall / BOT reset / bus reset).
 * ISR or init context only; consumer pop is IRQ-masked. */
static inline void out_ring_flush(out_ring_t *r)
{
    r->tail = r->head;
}

#endif
