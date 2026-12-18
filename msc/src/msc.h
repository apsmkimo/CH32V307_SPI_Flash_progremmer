/* USB Mass Storage (BOT/SCSI) + virtual FAT16, streaming v3.
 * Written from the USB MSC Bulk-Only Transport, SCSI (SPC/SBC)
 * and FAT16 (Microsoft FAT spec) specifications.
 * v3 transport: USBHS bulk EP1 OUT / EP2 IN, 512-byte packets
 * (MSC_TRANSPORT_HS, firmware). Host tests use the legacy
 * 64-byte USBFS stub interface. msc_poll() (main loop) does
 * all protocol work so CDC on the FS port stays responsive. */
#ifndef MSC_H
#define MSC_H
#include <stdint.h>

#ifdef MSC_TRANSPORT_HS
#define MSC_EP_OUT 1u
#define MSC_EP_IN  2u
#define MSC_PKT_SIZE 512u
/* Provided by usbhs_device.c. OUT buffer is the EP1 DMA
 * buffer; ISR sets ready + NAKs EP1, msc_poll consumes and
 * calls usbhs_out_release() when ready for more. */
#include "usbhs_device.h"
#define msc_out_buf   usbhs_out_buf
#define msc_out_ready usbhs_out_ready
#define msc_out_len   usbhs_out_len
#else
#define MSC_EP_OUT 4u
#define MSC_EP_IN  5u
#define MSC_PKT_SIZE 64u
extern __attribute__((aligned(4))) uint8_t msc_out_buf[512];
extern volatile uint8_t msc_out_ready;
extern volatile uint16_t msc_out_len;
extern volatile uint8_t USBFS_DevConfig;
extern volatile uint8_t USBFS_Endp_Busy[];
uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf,
                          uint16_t len, uint8_t mod);
#define MSC_UEP_CPY_LOAD 1u
#endif

/* Provided by main.c. */
void msc_cdc_log(const char *s);   /* CDC log line (chunked) */
uint32_t msc_now_ms(void);         /* v3.8 monotonic ms (wrap-safe diff) */
void Delay_Us(uint32_t n);         /* provided by main.c */
void msc_led_toggle(void);         /* red LED activity toggle */

/* capacity_bytes: detected flash size (already sanity-checked /
 * fallback applied by caller); jedec: raw 3 ID bytes for
 * STATUS.TXT. Builds the virtual FAT16 volume in RAM. */
void msc_init(uint32_t capacity_bytes, const uint8_t jedec[3],
              int capacity_fallback);
void msc_poll(void);
void msc_on_bus_reset(void);       /* from USBHS ISR */
void msc_bot_reset(void);          /* class request 0xFF */
void msc_on_clear_halt(uint8_t ep_addr); /* OUT or IN|0x80 */
void msc_print_status(void);       /* CDC 'm' command */
/* v3.11: adopt a live JEDEC re-read (CDC 'm') into the
 * cached ID / chip capacity used by status + programming
 * bounds. The mounted FAT volume geometry is NOT resized
 * under the host; if it no longer matches the chip, the
 * status says to replug. Returns 1 = adopted and volume
 * matches, 0 = adopted but volume sized at boot differs,
 * -1 = deferred (different chip while RECEIVING/VERIFYING,
 * cache untouched so an active run keeps its bounds). */
int msc_update_jedec(const uint8_t jedec[3],
                     uint32_t capacity_bytes,
                     int capacity_fallback);
/* v3.7 CONFIG.INI. spi_speed: 0=auto, else cap in MHz
 * (6/12/24/48). offset: chip program start, 4KB aligned.
 * v3.16: drive_low=1 (default) uses GPIO_Speed_10MHz slew
 * on CS/SCK/MOSI instead of 50MHz (less ringing on Dupont
 * wiring); drive=high restores 50MHz. learned_cap: MHz cap
 * learned from a data verify error (0=none); effective cap
 * is the lower of spi_speed (auto=48) and learned_cap.
 * Cleared by 'C' reset or by explicitly setting spi_speed. */
struct msc_config { uint8_t verify; uint8_t spi_speed;
                    uint8_t drive_low; uint8_t learned_cap;
                    uint32_t offset; };
void msc_config_init(const struct msc_config *cfg);
uint8_t msc_config_effective_cap(void); /* 0=auto */
void msc_config_get(struct msc_config *cfg);
void msc_config_print(void);       /* CDC 'c' command */
void msc_config_reset(void);       /* CDC 'C': defaults+persist */
/* Provided by main.c: persist to MCU flash config page
 * (1=ok) and re-negotiate SPI at/below the cap (never
 * above; 8/8 JEDEC stability still required). */
int cfg_persist(const struct msc_config *cfg);
void cfg_apply_spi_speed(uint8_t cap_mhz);
void cfg_apply_drive(uint8_t drive_low); /* v3.16: GPIO slew */
/* v3.16: main.c reports the new speed after a data-error
 * drop; msc.c records it as learned_cap and persists
 * (deferred to idle so MCU-flash erase cannot stall BOT). */
void msc_learn_speed_cap(uint8_t cap_mhz);
void msc_finalize(void);           /* CDC 'f' / eject: arm verify */
void msc_verify_step(void);        /* non-blocking verify chunk */

/* Provided by main.c: SPI flash ops (4-byte opcodes).
 * Return 1 on success, 0 on timeout/error. program len<=256
 * and must not cross a 256B page boundary. */
int prog_flash_prepare(void); /* v3.3: JEDEC re-verify + speed drop;
                               * 0 = refuse to program */
int prog_flash_erase4k(uint32_t addr);
int prog_flash_erase64k(uint32_t addr); /* BE4B 0xDC */
int prog_flash_program(uint32_t addr, const uint8_t *buf, uint32_t len);
int prog_flash_read(uint32_t addr, uint8_t *buf, uint32_t len);
int prog_flash_speed_drop(void); /* v3.13: drop SPI clock one
                               * step after a data readback
                               * error; 1=dropped, 0=at floor */
int prog_flash_recover(void); /* v3.9: SPI reinit + wait WIP +
                               * JEDEC re-verify after a flash op
                               * timeout; 1 = chip responding */
void msc_led_result(int pass);     /* 1=PASS blue, 0=FAIL red */

#endif
