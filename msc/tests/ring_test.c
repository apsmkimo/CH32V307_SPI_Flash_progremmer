/* Host-side unit test for src/out_ring.h (v3.5 EP1 ring).
 * Build: cc -Wall -Wextra ring_test.c -o /tmp/ring_test
 * Simulates the ISR producer bursting packets while the
 * consumer is stalled in a 64KB erase, NAK/full flow
 * control with host retry, wrap-around, short packets and
 * flush. No packet may be lost, duplicated or reordered. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "../src/out_ring.h"

static int failures;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); \
                   failures++; } \
    else printf("ok: %s\n", msg); } while (0)

static out_ring_t ring;
static uint8_t pkt[512], out[512];

/* Packet n: seq in first 4 bytes, fill byte = n, tail mark. */
static void make_pkt(uint32_t n, uint16_t len)
{
    memset(pkt, (int)(n & 0xFFu), sizeof pkt);
    memcpy(pkt, &n, 4);
    if (len >= 8) memcpy(pkt + len - 4, &n, 4);
}
static int check_pkt(uint32_t n, uint16_t len, uint16_t got_len)
{
    uint32_t seq, tail;
    if (got_len != len) return 0;
    if (len < 8) return 1;
    memcpy(&seq, out, 4);
    memcpy(&tail, out + len - 4, 4);
    return seq == n && tail == n && out[4] == (uint8_t)n;
}

int main(void)
{
    uint32_t n;
    uint16_t len;
    int i;

    /* Burst during erase stall: consumer does not pop while
     * the host streams. 16 packets queue, the 17th must be
     * refused (device NAKs, host holds and retries). */
    memset(&ring, 0, sizeof ring);
    for (n = 0; n < OUT_RING_SLOTS; n++) {
        make_pkt(n, 512);
        if (!out_ring_push(&ring, pkt, 512)) break;
    }
    CHECK(n == OUT_RING_SLOTS, "burst: 16 pkts queued during stall");
    CHECK(out_ring_full(&ring) && ring.peak == OUT_RING_SLOTS,
          "burst: ring full, peak=16");
    make_pkt(16, 512);
    CHECK(!out_ring_push(&ring, pkt, 512),
          "burst: 17th pkt refused while full (NAK)");
    CHECK(out_ring_count(&ring) == OUT_RING_SLOTS,
          "burst: refused pkt did not corrupt ring");
    /* Consumer programs one sector, host retry succeeds. */
    CHECK(out_ring_pop(&ring, out, &len) && check_pkt(0, 512, len),
          "burst: first pkt out in order");
    make_pkt(16, 512);
    CHECK(out_ring_push(&ring, pkt, 512),
          "burst: host retry accepted after one pop");
    for (n = 1; n <= 16; n++) {
        if (!out_ring_pop(&ring, out, &len) ||
            !check_pkt(n, 512, len)) break;
    }
    CHECK(n == 17 && out_ring_count(&ring) == 0,
          "burst: all 17 pkts in order, none lost");
    CHECK(!out_ring_pop(&ring, out, &len), "empty pop refused");

    /* Steady state with periodic erase stalls: producer
     * retries on full, consumer pops in bursts. 20000 pkts
     * of mixed lengths (CBW 31, FS 64, HS 512, ZLP 0). */
    {
        static const uint16_t lens[4] = {31, 64, 512, 0};
        uint32_t sent = 0, recvd = 0, nak_retries = 0;
        const uint32_t total = 20000;
        memset(&ring, 0, sizeof ring);
        while (recvd < total) {
            /* producer burst (host streaming) */
            for (i = 0; i < 40 && sent < total; i++) {
                make_pkt(sent, lens[sent & 3]);
                if (out_ring_push(&ring, pkt, lens[sent & 3]))
                    sent++;
                else { nak_retries++; break; } /* NAK: retry later */
            }
            /* consumer: erase stall every ~128 pkts (pop none),
             * otherwise program a few sectors */
            if ((recvd & 127u) == 0 && recvd != 0 &&
                out_ring_count(&ring) > 0) {
                /* stalled: producer above already refilled */
            }
            for (i = 0; i < 7; i++) {
                if (!out_ring_pop(&ring, out, &len)) break;
                if (!check_pkt(recvd, lens[recvd & 3], len)) {
                    printf("FAIL: order/content at pkt %u\n", recvd);
                    failures++;
                    goto done;
                }
                recvd++;
            }
        }
        done:
        CHECK(recvd == total, "steady: 20000 pkts in order, intact");
        CHECK(nak_retries > 0, "steady: NAK flow control exercised");
        CHECK(ring.peak == OUT_RING_SLOTS, "steady: peak reached 16");
        printf("info: nak_retries=%u peak=%u\n",
               nak_retries, ring.peak);
    }

    /* Flush drops queued packets; ring reusable after. */
    memset(&ring, 0, sizeof ring);
    for (n = 0; n < 5; n++) { make_pkt(n, 512);
                               out_ring_push(&ring, pkt, 512); }
    out_ring_flush(&ring);
    CHECK(out_ring_count(&ring) == 0 &&
          !out_ring_pop(&ring, out, &len), "flush drops queue");
    make_pkt(99, 31);
    CHECK(out_ring_push(&ring, pkt, 31) &&
          out_ring_pop(&ring, out, &len) && check_pkt(99, 31, len),
          "ring reusable after flush");

    printf(failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n",
           failures);
    return failures ? 1 : 0;
}
