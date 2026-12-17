/* USB Mass Storage (BOT/SCSI) + virtual FAT16, streaming v2.1.
 * Written from the USB MSC Bulk-Only Transport, SCSI (SPC/SBC)
 * and FAT16 (Microsoft FAT spec) specifications.
 * Endpoints: EP4 bulk OUT (CBW + WRITE data), EP5 bulk IN
 * (READ data + CSW), 64-byte packets on USBFS.
 * The module is a non-blocking state machine: the USBFS ISR
 * only flags EP4 packets / clears EP5 busy, msc_poll() (main
 * loop) does all protocol work so CDC stays responsive. */
#ifndef MSC_H
#define MSC_H
#include <stdint.h>

#define MSC_EP_OUT 4u
#define MSC_EP_IN  5u

/* EP4 DMA buffer + ISR handshake (ISR sets ready + NAKs EP4;
 * msc_poll consumes, then re-ACKs when ready for more). */
extern __attribute__((aligned(4))) uint8_t msc_out_buf[64];
extern volatile uint8_t msc_out_ready;
extern volatile uint8_t msc_out_len;

/* Provided by the USBFS device stack. */
extern volatile uint8_t USBFS_DevConfig;
extern volatile uint8_t USBFS_Endp_Busy[];
uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf,
                          uint16_t len, uint8_t mod);
#define MSC_UEP_CPY_LOAD 1u /* == DEF_UEP_CPY_LOAD */

/* Provided by main.c. */
void msc_cdc_log(const char *s);   /* CDC log line (chunked) */
void Delay_Us(uint32_t n);         /* provided by main.c */
void msc_led_toggle(void);         /* red LED activity toggle */

/* capacity_bytes: detected flash size (already sanity-checked /
 * fallback applied by caller); jedec: raw 3 ID bytes for
 * STATUS.TXT. Builds the virtual FAT16 volume in RAM. */
void msc_init(uint32_t capacity_bytes, const uint8_t jedec[3],
              int capacity_fallback);
void msc_poll(void);
void msc_on_bus_reset(void);       /* from USBFS ISR */
void msc_bot_reset(void);          /* class request 0xFF */
void msc_on_clear_halt(uint8_t ep_addr); /* 0x04 or 0x85 */
void msc_print_status(void);       /* CDC 'm' command */
void msc_finalize(void);           /* CDC 'f' / eject: verify */

/* Provided by main.c: SPI flash ops (4-byte opcodes).
 * Return 1 on success, 0 on timeout/error. program len<=256
 * and must not cross a 256B page boundary. */
int prog_flash_erase4k(uint32_t addr);
int prog_flash_program(uint32_t addr, const uint8_t *buf, uint32_t len);
int prog_flash_read(uint32_t addr, uint8_t *buf, uint32_t len);
void msc_led_result(int pass);     /* 1=PASS blue, 0=FAIL red */

#endif
