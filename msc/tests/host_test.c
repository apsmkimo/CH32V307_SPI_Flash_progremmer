/* Host-side BOT simulation for src/msc.c (no hardware).
 * Build: cc -DMSC_HOST_TEST host_test.c ../src/msc.c -o /tmp/msc_test
 * Drives CBW/WRITE packets through msc_out_buf, captures EP5 IN
 * chunks via a USBFS_Endp_DataUp stub, checks CSW + FAT content. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "../src/msc.h"

volatile uint8_t USBFS_DevConfig = 1;
volatile uint8_t USBFS_Endp_Busy[8];
static uint8_t in_capture[65536];
static uint32_t in_len;
static int failures;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); \
                   failures++; } \
    else printf("ok: %s\n", msg); } while (0)

uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf,
                          uint16_t len, uint8_t mod){
    (void)mod;
    if (USBFS_Endp_Busy[endp]) return 1;
    memcpy(in_capture + in_len, pbuf, len);
    in_len += len;
    USBFS_Endp_Busy[endp] = 1; /* ISR clears on next poll tick */
    return 0;
}
static char log_capture[65536];
static uint32_t log_len;
void msc_cdc_log(const char *s){
    printf("LOG %s", s);
    uint32_t n = strlen(s);
    if (log_len + n < sizeof(log_capture)) {
        memcpy(log_capture + log_len, s, n);
        log_len += n; log_capture[log_len] = 0;
    }
}
/* Simulated SPI flash: 64MB, erase=FF, program=AND */
static uint8_t *sim_flash;
static int led_result_seen = -1;
void msc_led_result(int pass){ led_result_seen = pass; }
int prog_flash_erase4k(uint32_t addr){
    memset(sim_flash + addr, 0xFF, 4096); return 1;
}
int prog_flash_program(uint32_t addr, const uint8_t *buf, uint32_t len){
    uint32_t i;
    for (i = 0; i < len; i++) sim_flash[addr + i] &= buf[i];
    return 1;
}
int prog_flash_read(uint32_t addr, uint8_t *buf, uint32_t len){
    memcpy(buf, sim_flash + addr, len); return 1;
}
void msc_led_toggle(void){}
void Delay_Us(uint32_t n){ (void)n; }

/* Poll until state settles: simulate EP5 IN completion each tick. */
static void pump(int ticks){
    int i;
    for (i = 0; i < ticks; i++) {
        USBFS_Endp_Busy[MSC_EP_IN] = 0;
        msc_poll();
    }
}
static uint32_t tag_ctr = 0x1000;
static void send_cbw(const uint8_t *cb, uint8_t cb_len,
                     uint32_t xfer_len, int dir_in){
    memset(msc_out_buf, 0, 64);
    memcpy(msc_out_buf, "USBC", 4);
    memcpy(msc_out_buf + 4, &tag_ctr, 4);
    memcpy(msc_out_buf + 8, &xfer_len, 4);
    msc_out_buf[12] = dir_in ? 0x80 : 0x00;
    msc_out_buf[14] = cb_len;
    memcpy(msc_out_buf + 15, cb, cb_len);
    in_len = 0;
    msc_out_len = 31;
    msc_out_ready = 1;
    pump(4);
}
/* After data phase, last 13 captured bytes must be a good CSW. */
static int check_csw(uint32_t want_residue, const char *what){
    uint8_t *csw;
    pump(8);
    if (in_len < 13) { printf("FAIL: %s no CSW\n", what); failures++; return 0; }
    csw = in_capture + in_len - 13;
    if (memcmp(csw, "USBS", 4) || csw[12] != 0) {
        printf("FAIL: %s CSW sig/status=%d\n", what, csw[12]);
        failures++; return 0;
    }
    uint32_t residue; memcpy(&residue, csw + 8, 4);
    if (residue != want_residue) {
        printf("FAIL: %s residue=%u want %u\n", what, residue, want_residue);
        failures++; return 0;
    }
    printf("ok: %s CSW pass residue=%u\n", what, residue);
    return 1;
}
static void scsi_read10(uint32_t lba, uint16_t count, uint8_t *out){
    uint8_t cb[10] = {0x28,0,0,0,0,0,0,0,0,0};
    cb[2]=lba>>24; cb[3]=lba>>16; cb[4]=lba>>8; cb[5]=lba;
    cb[7]=count>>8; cb[8]=count;
    send_cbw(cb, 10, (uint32_t)count * 512, 1);
    pump(count * 16 + 16);
    memcpy(out, in_capture, (uint32_t)count * 512);
    check_csw(0, "READ(10)");
}
static void scsi_write10(uint32_t lba, uint16_t count, const uint8_t *data){
    uint8_t cb[10] = {0x2A,0,0,0,0,0,0,0,0,0};
    uint32_t total = (uint32_t)count * 512, off;
    cb[2]=lba>>24; cb[3]=lba>>16; cb[4]=lba>>8; cb[5]=lba;
    cb[7]=count>>8; cb[8]=count;
    send_cbw(cb, 10, total, 0);
    for (off = 0; off < total; off += 64) {
        memcpy(msc_out_buf, data + off, 64);
        msc_out_len = 64;
        msc_out_ready = 1;
        pump(2);
    }
    check_csw(0, "WRITE(10)");
}
static uint16_t le16(const uint8_t *p){ return p[0] | (p[1] << 8); }
static uint32_t le32(const uint8_t *p){
    return p[0] | (p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

int main(void){
    uint8_t jedec[3] = {0xC2, 0x20, 0x1A};
    static uint8_t sec[8192];
    uint8_t cb[16];
    sim_flash = malloc(64u * 1024 * 1024);
    memset(sim_flash, 0xFF, 64u * 1024 * 1024);
    msc_init(64u * 1024 * 1024, jedec, 0);

    /* INQUIRY */
    memset(cb, 0, sizeof cb); cb[0] = 0x12; cb[4] = 36;
    send_cbw(cb, 6, 36, 1); pump(8);
    CHECK(in_len == 36 + 13 && in_capture[1] == 0x80 &&
          !memcmp(in_capture + 8, "CH32V307", 8), "INQUIRY");
    check_csw(0, "INQUIRY");

    /* TEST UNIT READY + READ CAPACITY */
    memset(cb, 0, sizeof cb); cb[0] = 0x00;
    send_cbw(cb, 6, 0, 0); check_csw(0, "TEST UNIT READY");
    memset(cb, 0, sizeof cb); cb[0] = 0x25;
    send_cbw(cb, 10, 8, 1); pump(8);
    uint32_t last_lba = ((uint32_t)in_capture[0]<<24)|(in_capture[1]<<16)|
                        (in_capture[2]<<8)|in_capture[3];
    CHECK(last_lba == 131071, "READ CAPACITY last LBA 131071 (64MB)");
    check_csw(0, "READ CAPACITY");

    /* Boot sector BPB */
    scsi_read10(0, 1, sec);
    CHECK(sec[510]==0x55 && sec[511]==0xAA, "BPB 55AA");
    CHECK(le16(sec+11)==512 && sec[13]==16 && sec[16]==2,
          "BPB 512B/sec spc=16 nfats=2");
    uint32_t fat_sec = le16(sec+22), root_start = 1 + 2*fat_sec;
    uint32_t data_start = root_start + 8;
    CHECK(le32(sec+32)==131072, "BPB total sectors 131072");
    CHECK(!memcmp(sec+54,"FAT16   ",8), "BPB FAT16 type");
    printf("info: fat_sec=%u root_lba=%u data_lba=%u\n",
           fat_sec, root_start, data_start);

    /* Root dir: label, README, STATUS */
    scsi_read10(root_start, 1, sec);
    CHECK(!memcmp(sec, "FLASH PROG ", 11) && sec[11]==0x08, "vol label");
    CHECK(!memcmp(sec+32, "README  TXT", 11), "README.TXT entry");
    CHECK(!memcmp(sec+64, "STATUS  TXT", 11) && le32(sec+64+28)==512,
          "STATUS.TXT entry size 512");

    /* STATUS content (cluster 3) */
    scsi_read10(data_start + 16, 1, sec);
    CHECK(strstr((char*)sec, "C2 20 1A") && strstr((char*)sec, "64 MB"),
          "STATUS.TXT JEDEC+capacity");

    /* Simulate host copying Flash.rom: root entry cluster 4
     * size 0, data write, then size update to 3000. */
    scsi_read10(root_start, 1, sec);
    uint8_t *e = sec + 96;
    memset(e, 0, 32); memcpy(e, "FLASH   ROM", 11);
    e[11] = 0x20; e[26] = 4; /* cluster 4, size 0 */
    scsi_write10(root_start, 1, sec);
    static uint8_t filedata[4096];
    memset(filedata, 0xA5, sizeof filedata);
    scsi_write10(data_start + 2*16, 6, filedata); /* cluster4, 6 sec */
    e[28] = 3000 & 0xFF; e[29] = 3000 >> 8;
    scsi_write10(root_start, 1, sec);

    /* STATUS now shows detected file + counted bytes */
    scsi_read10(data_start + 16, 1, sec);
    CHECK(strstr((char*)sec, "FLASH.ROM") &&
          strstr((char*)sec, "size=3000"),
          "STATUS.TXT last detected file");

    /* v2: eject finalizes + CRC verifies the 3000B file */
    log_len = 0; log_capture[0] = 0;
    memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02;
    send_cbw(cb, 6, 0, 0); check_csw(0, "eject finalize 3000B");
    CHECK(strstr(log_capture, "PASS: programmed + CRC32 verify OK"),
          "3000B streaming PASS on eject");
    CHECK(led_result_seen == 1, "LED result PASS");
    CHECK(sim_flash[0] == 0xA5 && sim_flash[2999] == 0xA5,
          "sim flash programmed");
    msc_on_bus_reset();   /* replug */

    /* SYNCHRONIZE CACHE + eject, then TUR must fail */
    memset(cb, 0, sizeof cb); cb[0] = 0x35;
    send_cbw(cb, 10, 0, 0); check_csw(0, "SYNCHRONIZE CACHE");
    memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02; /* LoEj */
    send_cbw(cb, 6, 0, 0); check_csw(0, "START STOP eject");
    memset(cb, 0, sizeof cb); cb[0] = 0x00;
    send_cbw(cb, 6, 0, 0); pump(8);
    CHECK(in_len >= 13 && in_capture[in_len-1] == 1,
          "TUR fails after eject");
    /* REQUEST SENSE: not ready / medium not present */
    memset(cb, 0, sizeof cb); cb[0] = 0x03; cb[4] = 18;
    send_cbw(cb, 6, 18, 1); pump(8);
    CHECK(in_capture[2]==0x02 && in_capture[12]==0x3A,
          "REQUEST SENSE 02/3A");
    check_csw(0, "REQUEST SENSE");
    /* replug */
    msc_on_bus_reset();
    memset(cb, 0, sizeof cb); cb[0] = 0x00;
    send_cbw(cb, 6, 0, 0); check_csw(0, "TUR ok after bus reset");

    /* Unknown opcode -> CSW fail, then sense 05/20 */
    memset(cb, 0, sizeof cb); cb[0] = 0xFF;
    send_cbw(cb, 6, 0, 0); pump(8);
    CHECK(in_len >= 13 && in_capture[in_len-1] == 1,
          "unknown opcode CSW fail");

    /* MODE SENSE(6) all pages, with block descriptor */
    memset(cb, 0, sizeof cb); cb[0] = 0x1A; cb[2] = 0x3F; cb[4] = 64;
    send_cbw(cb, 6, 64, 1); pump(8);
    CHECK(in_capture[3] == 8 && in_capture[10] == 0x02 &&
          in_capture[11] == 0x00 && in_capture[12] == 0x08,
          "MODE SENSE(6) blkdesc 512 + caching page");
    /* FLASH.BIN detection; System Volume Information ignored */
    scsi_read10(root_start, 1, sec);
    memset(sec + 96, 0, 32);
    memcpy(sec + 96, "SYSTEM~1   ", 11); sec[96+11] = 0x10; /* dir */
    memset(sec + 128, 0, 32);
    memcpy(sec + 128, "FLASH   BIN", 11); sec[128+11] = 0x20;
    sec[128+26] = 6; sec[128+28] = 0x00; sec[128+29] = 0x08; /* 2048 */
    scsi_write10(root_start, 1, sec);
    scsi_read10(data_start + 16, 1, sec);
    CHECK(strstr((char*)sec, "FLASH.BIN") &&
          strstr((char*)sec, "size=2048"), "FLASH.BIN detected");
    /* Invalid CBW -> stall state, BOT reset recovers */
    memset(msc_out_buf, 0xEE, 64);
    in_len = 0; msc_out_len = 31; msc_out_ready = 1; pump(4);
    msc_bot_reset(); pump(4);
    memset(cb, 0, sizeof cb); cb[0] = 0x00;
    send_cbw(cb, 6, 0, 0); check_csw(0, "TUR ok after BOT reset");
    /* v2 streaming: 11845B file, clusters 10->11 (spc=16,
     * 8KB/cluster), data written out of order (cluster 11
     * sectors first, then cluster 10), FAT chain written
     * after first data cluster (window), eject -> PASS. */
    {
        static uint8_t big[16384];
        uint32_t i;
        for (i = 0; i < sizeof(big); i++)
            big[i] = (uint8_t)(i * 37u + (i >> 8));
        memset(sim_flash, 0xFF, 64u * 1024 * 1024);
        led_result_seen = -1;
        /* root entry FLASH.ROM cluster 10 size 0 */
        scsi_read10(root_start, 1, sec);
        memset(sec + 96, 0, 32);
        memcpy(sec + 96, "FLASH   ROM", 11);
        sec[96+11] = 0x20; sec[96+26] = 10;
        memset(sec + 128, 0, 32);
        scsi_write10(root_start, 1, sec);
        /* data: cluster 11 first (file offset 8192..), 8 sec */
        scsi_write10(data_start + 9*16, 8, big + 8192);
        /* FAT chain 10->11->EOC (FAT1 sector 1) */
        scsi_read10(1, 1, sec);
        sec[10*2] = 11; sec[10*2+1] = 0;
        sec[11*2] = 0xFF; sec[11*2+1] = 0xFF;
        scsi_write10(1, 1, sec);
        /* data: cluster 10 (offset 0..8191), 16 sec */
        scsi_write10(data_start + 8*16, 16, big);
        /* size update 11845 */
        scsi_read10(root_start, 1, sec);
        sec[96+28] = 11845 & 0xFF; sec[96+29] = 11845 >> 8;
        scsi_write10(root_start, 1, sec);
        log_len = 0; log_capture[0] = 0;
        memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02;
        send_cbw(cb, 6, 0, 0); check_csw(0, "eject finalize 11845B");
        CHECK(strstr(log_capture, "PASS: programmed + CRC32 verify OK"),
              "11845B out-of-order streaming PASS");
        CHECK(!memcmp(sim_flash, big, 11845),
              "sim flash matches 11845B file");
        CHECK(led_result_seen == 1, "LED PASS 11845B");
        /* STATUS shows PASS */
        msc_on_bus_reset();
        scsi_read10(data_start + 16, 1, sec);
        CHECK(strstr((char*)sec, "PASS"), "STATUS.TXT PASS state");
        /* incomplete copy: new file, partial data, eject -> FAIL */
        scsi_read10(root_start, 1, sec);
        sec[96+26] = 20; sec[96+28] = 0; sec[96+29] = 0x20; /* 8192 */
        scsi_write10(root_start, 1, sec);
        scsi_write10(data_start + 18*16, 4, big); /* only 2KB */
        log_len = 0; log_capture[0] = 0;
        memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02;
        send_cbw(cb, 6, 0, 0); check_csw(0, "eject incomplete");
        CHECK(strstr(log_capture, "FAIL: incomplete"),
              "incomplete copy FAIL");
        CHECK(led_result_seen == 0, "LED FAIL incomplete");
        msc_on_bus_reset();
    }
    /* v2.1 regression (2026-12-17 user log): host creates
     * FLASH.ROM size=0 start_cluster=0, writes data sectors
     * (cluster 7) BEFORE the final dir update sets
     * size=670 start_cluster=7. Data must not be lost, and
     * the 0->7 cluster transition must not restart the copy.
     * Sequence: dir 0/0 -> data (2 sec) -> FAT 7=EOC ->
     * dir 670/7 -> eject -> PASS, flash matches 670B. */
    {
        static uint8_t small[1024];
        uint32_t i;
        for (i = 0; i < sizeof(small); i++)
            small[i] = (uint8_t)(i * 13u + 0x5Au);
        memset(sim_flash, 0xFF, 64u * 1024 * 1024);
        led_result_seen = -1;
        msc_init(64u * 1024 * 1024, jedec, 0);
        /* root entry FLASH.ROM size 0 cluster 0 */
        scsi_read10(root_start, 1, sec);
        memset(sec + 96, 0, 32);
        memcpy(sec + 96, "FLASH   ROM", 11);
        sec[96+11] = 0x20; /* cluster 0, size 0 */
        scsi_write10(root_start, 1, sec);
        /* data sectors at cluster 7 before dir knows it */
        scsi_write10(data_start + 5*16, 2, small);
        /* FAT chain cluster 7 = EOC */
        scsi_read10(1, 1, sec);
        sec[7*2] = 0xFF; sec[7*2+1] = 0xFF;
        scsi_write10(1, 1, sec);
        /* final dir update size=670 cluster=7 */
        scsi_read10(root_start, 1, sec);
        sec[96+26] = 7;
        sec[96+28] = 670 & 0xFF; sec[96+29] = 670 >> 8;
        log_len = 0; log_capture[0] = 0;
        scsi_write10(root_start, 1, sec);
        CHECK(!strstr(log_capture,
                      "streaming program started"),
              "670B 0->7 cluster does not restart copy");
        log_len = 0; log_capture[0] = 0;
        memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02;
        send_cbw(cb, 6, 0, 0); check_csw(0, "eject finalize 670B");
        CHECK(strstr(log_capture, "PASS: programmed + CRC32 verify OK"),
              "670B data-before-cluster PASS on eject");
        CHECK(!memcmp(sim_flash, small, 670),
              "sim flash matches 670B file");
        CHECK(led_result_seen == 1, "LED PASS 670B");
        msc_on_bus_reset();
    }
    /* v2.1 guard: a foreign/system sector buffered during
     * the unknown-cluster phase must not be mis-programmed.
     * 9000B file on non-contiguous clusters 7->9, system
     * sector on cluster 8 (FAT EOC, not in chain) written
     * while dir still says cluster=0. Contiguous fallback
     * would map cluster 8 onto file offset 8192; the purge
     * must drop it instead -> PASS, flash matches file. */
    {
        static uint8_t big2[16384];
        static uint8_t syssec[512];
        uint32_t i;
        for (i = 0; i < sizeof(big2); i++)
            big2[i] = (uint8_t)(i * 29u + 0x11u);
        memset(syssec, 0xEE, sizeof(syssec));
        memset(sim_flash, 0xFF, 64u * 1024 * 1024);
        led_result_seen = -1;
        msc_init(64u * 1024 * 1024, jedec, 0);
        scsi_read10(root_start, 1, sec);
        memset(sec + 96, 0, 32);
        memcpy(sec + 96, "FLASH   ROM", 11);
        sec[96+11] = 0x20; /* cluster 0, size 0 */
        scsi_write10(root_start, 1, sec);
        /* system sector cluster 8 + file data 7 and 9,
         * all before the dir update reveals cluster 7 */
        scsi_write10(data_start + 6*16, 1, syssec);
        scsi_write10(data_start + 5*16, 16, big2);
        scsi_write10(data_start + 7*16, 2, big2 + 8192);
        /* FAT: 7->9, 9=EOC, 8=EOC (foreign) */
        scsi_read10(1, 1, sec);
        sec[7*2] = 9;    sec[7*2+1] = 0;
        sec[9*2] = 0xFF; sec[9*2+1] = 0xFF;
        sec[8*2] = 0xFF; sec[8*2+1] = 0xFF;
        scsi_write10(1, 1, sec);
        scsi_read10(root_start, 1, sec);
        sec[96+26] = 7;
        sec[96+28] = 9000 & 0xFF; sec[96+29] = 9000 >> 8;
        scsi_write10(root_start, 1, sec);
        log_len = 0; log_capture[0] = 0;
        memset(cb, 0, sizeof cb); cb[0] = 0x1B; cb[4] = 0x02;
        send_cbw(cb, 6, 0, 0); check_csw(0, "eject finalize 9000B");
        CHECK(strstr(log_capture, "PASS: programmed + CRC32 verify OK"),
              "9000B foreign-sector-in-window PASS");
        CHECK(!memcmp(sim_flash, big2, 9000),
              "sim flash matches 9000B, no system sector");
        CHECK(led_result_seen == 1, "LED PASS 9000B");
        msc_on_bus_reset();
    }
    /* Geometry scaling: 16MB -> spc=4, last LBA 32767 */
    msc_init(16u * 1024 * 1024, jedec, 0);
    memset(cb, 0, sizeof cb); cb[0] = 0x25;
    send_cbw(cb, 10, 8, 1); pump(8);
    last_lba = ((uint32_t)in_capture[0]<<24)|(in_capture[1]<<16)|
               (in_capture[2]<<8)|in_capture[3];
    CHECK(last_lba == 32767, "16MB READ CAPACITY");
    check_csw(0, "16MB READ CAPACITY");
    scsi_read10(0, 1, sec);
    CHECK(sec[13] == 4, "16MB BPB spc=4");

    printf(failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n",
           failures);
    return failures ? 1 : 0;
}
