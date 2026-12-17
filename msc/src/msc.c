/* USB MSC BOT + SCSI + virtual FAT16 (streaming v2.1).
 * Implemented from the USB Mass Storage Bulk-Only Transport
 * spec, SCSI SPC/SBC command set and the FAT16 on-disk format.
 * Dragged Flash.rom/Flash.bin is stream-programmed to the SPI
 * flash as WRITE(10) data arrives (see streaming programmer
 * section below); eject or CDC 'f' finalizes + CRC verifies. */
#include "msc.h"
#ifdef MSC_HOST_TEST
#include <string.h>
#else
#include "ch32v30x_usbfs_device.h" /* USBFSD regs, DEF_UEP_* */
#include "string.h"                /* freestanding shim */
#endif

#define SECTOR_SIZE   512u
#define ROOT_ENTRIES  128u
#define ROOT_SECTORS  (ROOT_ENTRIES * 32u / SECTOR_SIZE) /* 8 */
#define FAT_RAM_SECTORS 34u   /* clusters<=8192 -> FAT<=33 sec */
#define CACHE_SECTORS 4u      /* recent data sectors (subdirs) */
#define README_CLUSTER 2u
#define STATUS_CLUSTER 3u
#define STATUS_SIZE   512u    /* fixed, content regenerated */

__attribute__((aligned(4))) uint8_t msc_out_buf[64];
volatile uint8_t msc_out_ready;
volatile uint8_t msc_out_len;

/* ---- volume geometry / RAM images ---- */
static uint32_t vol_capacity;      /* bytes */
static uint32_t vol_sectors;
static uint8_t  vol_spc;           /* sectors per cluster */
static uint32_t vol_fat_sectors;
static uint32_t vol_root_start;    /* LBA */
static uint32_t vol_data_start;    /* LBA of cluster 2 */
static uint32_t vol_clusters;
static uint8_t  jedec_id[3];
static int      capacity_fallback;
static uint8_t  boot_sector[SECTOR_SIZE];
static uint8_t  fat_ram[FAT_RAM_SECTORS * SECTOR_SIZE];
static uint8_t  root_ram[ROOT_SECTORS * SECTOR_SIZE];
static struct { uint32_t lba; uint8_t pinned; uint8_t data[SECTOR_SIZE]; }
    sector_cache[CACHE_SECTORS];
static uint8_t  cache_victim;

/* ---- detected file / state ---- */
static int      ejected;
static int      prevent_removal;
static char     last_name[13];     /* "FLASH.ROM" or "" */
static uint32_t last_size;
static uint32_t last_cluster;
static uint32_t file_data_bytes;   /* counted since detection */
static uint32_t total_data_bytes;  /* all data-region writes */
static uint32_t summary_size, summary_counted;
static uint8_t  sense_key, sense_asc, sense_ascq;

/* ---- BOT state machine ---- */
enum bot_state { BOT_IDLE, BOT_DATA_IN, BOT_DATA_OUT,
                 BOT_CSW, BOT_WAIT_RESET };
enum in_src { SRC_BUF, SRC_SECTORS };
static enum bot_state state;
static uint32_t cbw_tag, cbw_len;
static int      cbw_dir_in;
static uint8_t  csw_status;        /* 0 pass, 1 fail, 2 phase */
static uint32_t xfer_done;         /* bytes moved this CBW */
static uint8_t  resp_buf[64];
static enum in_src in_src;
static uint32_t in_to_send, in_sent;
static int      in_flight, zlp_needed, zlp_sent;
static uint8_t  csw_buf[13];
static int      csw_sent;
static uint32_t cur_lba;           /* read/write sector cursor */
static uint32_t sectors_left;
static uint8_t  sector_buf[SECTOR_SIZE];
static uint32_t sector_off;        /* read offset / write fill */
static int      out_discard;       /* consume + throw away */
static uint32_t out_remaining;     /* host bytes still to take */
static uint8_t  clear_halt_seen;   /* bit0 EP4, bit1 EP5 */
static volatile int bot_reset_log_pending;

/* ---- small helpers ---- */
static void put_le16(uint8_t *p, uint16_t v){
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put_le32(uint8_t *p, uint32_t v){
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t get_le16(const uint8_t *p){
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t get_le32(const uint8_t *p){
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put_be16(uint8_t *p, uint16_t v){
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static void put_be32(uint8_t *p, uint32_t v){
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static uint16_t get_be16(const uint8_t *p){
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t get_be32(const uint8_t *p){
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- CDC log line builder ---- */
static char log_buf[176];
static uint32_t log_pos;
static void log_begin(void){
    const char *p = "[MSC] ";
    log_pos = 0;
    while (*p) log_buf[log_pos++] = *p++;
}
static void log_str(const char *s){
    while (*s && log_pos < sizeof(log_buf) - 4)
        log_buf[log_pos++] = *s++;
}
static void log_u32(uint32_t v){
    char tmp[10]; int n = 0;
    if (!v) { log_str("0"); return; }
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n && log_pos < sizeof(log_buf) - 4)
        log_buf[log_pos++] = tmp[--n];
}
static void log_hex8(uint8_t v){
    static const char hex[] = "0123456789ABCDEF";
    if (log_pos < sizeof(log_buf) - 5) {
        log_buf[log_pos++] = hex[v >> 4];
        log_buf[log_pos++] = hex[v & 0x0Fu];
    }
}
static void log_end(void){
    log_str("\r\n");
    log_buf[log_pos] = 0;
    msc_cdc_log(log_buf);
}
static void log_simple(const char *s){
    log_begin(); log_str(s); log_end();
}

/* ---- endpoint register helpers (no-ops in host test) ---- */
static void ep4_release(void){
#ifndef MSC_HOST_TEST
    USBFSD->UEP4_RX_CTRL = (uint8_t)(
        (USBFSD->UEP4_RX_CTRL & USBFS_UEP_R_TOG) |
        USBFS_UEP_R_RES_ACK);
#endif
}
static void ep4_stall(void){
#ifndef MSC_HOST_TEST
    USBFSD->UEP4_RX_CTRL = (uint8_t)(
        (USBFSD->UEP4_RX_CTRL & ~USBFS_UEP_R_RES_MASK) |
        USBFS_UEP_R_RES_STALL);
#endif
}
static void ep5_stall(void){
#ifndef MSC_HOST_TEST
    USBFSD->UEP5_TX_CTRL = (uint8_t)(
        (USBFSD->UEP5_TX_CTRL & ~USBFS_UEP_T_RES_MASK) |
        USBFS_UEP_T_RES_STALL);
#endif
}
static void ep5_nak(void){
#ifndef MSC_HOST_TEST
    USBFSD->UEP5_TX_CTRL = (uint8_t)(
        (USBFSD->UEP5_TX_CTRL & ~USBFS_UEP_T_RES_MASK) |
        USBFS_UEP_T_RES_NAK);
#endif
    USBFS_Endp_Busy[MSC_EP_IN] = 0;
}

/* ---- generated file contents ---- */
static const char readme_text[] =
    "CH32V307 SPI FLASH PROGRAMMER (MSC v2.1, STREAMING)\r\n"
    "\r\n"
    "Drag Flash.rom or Flash.bin onto this drive: it is\r\n"
    "erased/programmed to the SPI flash as it arrives\r\n"
    "(no staging). Eject the drive (or press f on the\r\n"
    "CDC COM port) to finish: firmware verifies CRC32\r\n"
    "by reading the flash back. Blue LED solid = PASS,\r\n"
    "red blink = FAIL. Open the COM port first and\r\n"
    "watch the [MSC] log lines.\r\n"
    "\r\n"
    "WARNING: programming erases the target sectors.\r\n"
    "Cancelling/unplugging mid-copy leaves a partial\r\n"
    "image. STATUS.TXT shows the last result. This is\r\n"
    "a USB Full-Speed drive (~0.5-1 MB/s + erase time).\r\n";

/* Append helpers for STATUS.TXT (fixed 512B, space padded). */
static uint32_t st_pos;
static void st_str(uint8_t *buf, const char *s){
    while (*s && st_pos < STATUS_SIZE - 2) buf[st_pos++] = (uint8_t)*s++;
}
static void st_u32(uint8_t *buf, uint32_t v){
    char tmp[10]; int n = 0;
    if (!v) { st_str(buf, "0"); return; }
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n && st_pos < STATUS_SIZE - 2) buf[st_pos++] = (uint8_t)tmp[--n];
}
static void st_hex8(uint8_t *buf, uint8_t v){
    static const char hex[] = "0123456789ABCDEF";
    if (st_pos < STATUS_SIZE - 3) {
        buf[st_pos++] = (uint8_t)hex[v >> 4];
        buf[st_pos++] = (uint8_t)hex[v & 0x0Fu];
    }
}
#define PROG_MAX_BYTES   (64u * 1024u * 1024u)
#define PROG_BLOCK       4096u
#define PROG_WINDOW_SECTORS 32u          /* 16KB reorder window */
#define PROG_INTERVALS   64u
#define PROG_CRC_NODES   64u
enum prog_state { PROG_IDLE, PROG_RECEIVING, PROG_PASS,
                  PROG_FAIL, PROG_ERROR };
static enum prog_state prog_state;
static uint32_t prog_size;               /* 0 = not known yet */
static uint32_t prog_received_sectors;   /* unique sectors */
static uint32_t prog_crc_expected, prog_crc_readback;
static int      prog_crc_invalid;
static const char *prog_error_msg;
static uint8_t  prog_erased_map[PROG_MAX_BYTES / PROG_BLOCK / 8];
static struct { uint32_t start, count; } prog_intervals[PROG_INTERVALS];
static uint32_t prog_interval_count;
static struct { uint32_t start, len, crc; uint8_t valid; }
    prog_crc_nodes[PROG_CRC_NODES];
static struct { uint32_t lba; uint8_t valid; uint8_t data[SECTOR_SIZE]; }
    prog_window[PROG_WINDOW_SECTORS];
static uint8_t  prog_rmw[PROG_BLOCK];
static uint32_t prog_last_log_kb;

static void gen_status(uint8_t *buf){
    memset(buf, ' ', STATUS_SIZE);
    st_pos = 0;
    st_str(buf, "CH32V307 SPI FLASH PROGRAMMER - STATUS\r\n");
    st_str(buf, "Mode: MSC v2.1 STREAMING (drag = erase+program)\r\n");
    st_str(buf, "JEDEC ID: ");
    st_hex8(buf, jedec_id[0]); st_str(buf, " ");
    st_hex8(buf, jedec_id[1]); st_str(buf, " ");
    st_hex8(buf, jedec_id[2]); st_str(buf, "\r\n");
    st_str(buf, "Capacity: ");
    st_u32(buf, vol_capacity >> 20);
    st_str(buf, " MB (");
    st_u32(buf, vol_sectors);
    st_str(buf, " sectors x 512, cluster ");
    st_u32(buf, (uint32_t)vol_spc * SECTOR_SIZE / 1024u);
    st_str(buf, " KB)\r\n");
    if (capacity_fallback)
        st_str(buf, "Note: JEDEC capacity fallback/clamped volume\r\n");
    st_str(buf, "State: ");
    st_str(buf, ejected ? "EJECTED (replug to remount)\r\n"
                        : "READY\r\n");
    st_str(buf, "Last detected file: ");
    if (last_name[0]) {
        st_str(buf, last_name);
        st_str(buf, " size=");
        st_u32(buf, last_size);
        st_str(buf, " start_cluster=");
        st_u32(buf, last_cluster);
        st_str(buf, " counted_data_bytes=");
        st_u32(buf, file_data_bytes);
        st_str(buf, "\r\n");
    } else {
        st_str(buf, "none yet - drag Flash.rom/Flash.bin here\r\n");
    }
    st_str(buf, "Total data bytes written: ");
    st_u32(buf, total_data_bytes);
    st_str(buf, "\r\n");
    st_str(buf, "Program state: ");
    st_str(buf, prog_state == PROG_IDLE ? "IDLE\r\n" :
                prog_state == PROG_RECEIVING ? "RECEIVING\r\n" :
                prog_state == PROG_PASS ? "PASS (CRC verify OK)\r\n" :
                prog_state == PROG_FAIL ? "FAIL\r\n" : "ERROR\r\n");
    if (prog_error_msg) {
        st_str(buf, "Error: "); st_str(buf, prog_error_msg);
        st_str(buf, "\r\n");
    }
    st_str(buf, "Received sectors: ");
    st_u32(buf, prog_received_sectors);
    st_str(buf, "  CRC expected=");
    st_hex8(buf, (uint8_t)(prog_crc_expected >> 24));
    st_hex8(buf, (uint8_t)(prog_crc_expected >> 16));
    st_hex8(buf, (uint8_t)(prog_crc_expected >> 8));
    st_hex8(buf, (uint8_t)prog_crc_expected);
    st_str(buf, " readback=");
    st_hex8(buf, (uint8_t)(prog_crc_readback >> 24));
    st_hex8(buf, (uint8_t)(prog_crc_readback >> 16));
    st_hex8(buf, (uint8_t)(prog_crc_readback >> 8));
    st_hex8(buf, (uint8_t)prog_crc_readback);
    st_str(buf, "\r\n");
    /* terminate last line, rest stays space padding */
    if (st_pos < STATUS_SIZE) buf[st_pos] = '\r';
    if (st_pos + 1 < STATUS_SIZE) buf[st_pos + 1] = '\n';
}

/* ---- virtual FAT16 ---- */
static void dir_entry(uint8_t *e, const char name11[11],
                      uint8_t attr, uint32_t cluster, uint32_t size){
    memset(e, 0, 32);
    memcpy(e, name11, 11);
    e[11] = attr;
    /* 2026-12-17, 00:00:00 (FAT date/time) */
    put_le16(e + 14, 0);
    put_le16(e + 16, (uint16_t)(((2026 - 1980) << 9) | (12 << 5) | 17));
    put_le16(e + 18, get_le16(e + 16));
    put_le16(e + 20, (uint16_t)(cluster >> 16));
    put_le16(e + 22, 0);
    put_le16(e + 24, get_le16(e + 16));
    put_le16(e + 26, (uint16_t)cluster);
    put_le32(e + 28, size);
}

void msc_init(uint32_t capacity_bytes, const uint8_t jedec[3],
              int fallback){
    uint32_t spc = 1, fat, data, clusters, need;
    int i;
    vol_capacity = capacity_bytes;
    capacity_fallback = fallback;
    jedec_id[0] = jedec[0]; jedec_id[1] = jedec[1];
    jedec_id[2] = jedec[2];
    vol_sectors = capacity_bytes / SECTOR_SIZE;
    while (vol_sectors / spc > 8192u && spc < 128u) spc *= 2;
    vol_spc = (uint8_t)spc;
    fat = 1;
    for (i = 0; i < 8; i++) {
        data = vol_sectors - 1 - 2 * fat - ROOT_SECTORS;
        clusters = data / spc;
        need = ((clusters + 2) * 2 + SECTOR_SIZE - 1) / SECTOR_SIZE;
        if (need == fat) break;
        fat = need;
    }
    if (fat > FAT_RAM_SECTORS) fat = FAT_RAM_SECTORS;
    vol_fat_sectors = fat;
    vol_root_start = 1 + 2 * fat;
    vol_data_start = vol_root_start + ROOT_SECTORS;
    vol_clusters = (vol_sectors - vol_data_start) / spc;

    /* Boot sector / BPB (superfloppy, no MBR) */
    memset(boot_sector, 0, SECTOR_SIZE);
    boot_sector[0] = 0xEB; boot_sector[1] = 0x3C; boot_sector[2] = 0x90;
    memcpy(boot_sector + 3, "CH32MSC ", 8);
    put_le16(boot_sector + 11, SECTOR_SIZE);
    boot_sector[13] = vol_spc;
    put_le16(boot_sector + 14, 1);          /* reserved */
    boot_sector[16] = 2;                    /* FATs */
    put_le16(boot_sector + 17, ROOT_ENTRIES);
    put_le16(boot_sector + 19,
             (uint16_t)(vol_sectors < 65536u ? vol_sectors : 0));
    boot_sector[21] = 0xF8;                 /* media */
    put_le16(boot_sector + 22, (uint16_t)fat);
    put_le16(boot_sector + 24, 63);         /* sectors/track */
    put_le16(boot_sector + 26, 255);        /* heads */
    put_le32(boot_sector + 28, 0);          /* hidden */
    put_le32(boot_sector + 32,
             vol_sectors < 65536u ? 0 : vol_sectors);
    boot_sector[36] = 0x80;                 /* drive number */
    boot_sector[38] = 0x29;                 /* ext boot sig */
    put_le32(boot_sector + 39, 0x30700001u);/* volume serial */
    memcpy(boot_sector + 43, "FLASH PROG ", 11);
    memcpy(boot_sector + 54, "FAT16   ", 8);
    boot_sector[510] = 0x55; boot_sector[511] = 0xAA;

    memset(fat_ram, 0, sizeof(fat_ram));
    put_le16(fat_ram + 0, 0xFFF8u);
    put_le16(fat_ram + 2, 0xFFFFu);
    put_le16(fat_ram + README_CLUSTER * 2, 0xFFFFu);
    put_le16(fat_ram + STATUS_CLUSTER * 2, 0xFFFFu);

    memset(root_ram, 0, sizeof(root_ram));
    dir_entry(root_ram, "FLASH PROG ", 0x08, 0, 0);
    dir_entry(root_ram + 32, "README  TXT", 0x20,
              README_CLUSTER, sizeof(readme_text) - 1);
    dir_entry(root_ram + 64, "STATUS  TXT", 0x20,
              STATUS_CLUSTER, STATUS_SIZE);

    for (i = 0; i < (int)CACHE_SECTORS; i++) {
        sector_cache[i].lba = 0xFFFFFFFFu;
        sector_cache[i].pinned = 0;
    }
    cache_victim = 0;
    ejected = 0; prevent_removal = 0;
    prog_state = PROG_IDLE; prog_size = 0;
    prog_received_sectors = 0; prog_error_msg = 0;
    prog_crc_expected = prog_crc_readback = 0;
    last_name[0] = 0; last_size = 0; last_cluster = 0;
    file_data_bytes = 0; total_data_bytes = 0;
    summary_size = 0; summary_counted = 0;
    sense_key = sense_asc = sense_ascq = 0;
    state = BOT_IDLE;
    msc_out_ready = 0; msc_out_len = 0;
    in_flight = 0;
}

static uint32_t cluster_first_lba(uint32_t cluster){
    return vol_data_start + (cluster - 2) * vol_spc;
}

/* ---- streaming programmer v2.1 ----
 * Data sectors are programmed as they arrive (no staging):
 * LBA -> cluster -> FAT chain index -> file offset. NOR pages
 * can be programmed in any order once their 4KB block is
 * erased, so out-of-order data is fine; only sectors whose
 * cluster mapping is not known yet (FAT/dir not updated) wait
 * in a 16KB reorder window. CRC32 of the received file is
 * kept as a segment-combine tree (crc32_combine over 512B
 * leaves), so CRC also works for any arrival order without
 * storing the file. CRC length is file size rounded up to
 * 512B (final-sector padding as written by the host), clamped
 * to chip capacity; verify reads back the same range. */
static uint32_t crc32_update(uint32_t crc, const uint8_t *buf,
                             uint32_t len){
    uint32_t i; int k;
    crc = ~crc;
    for (i = 0; i < len; i++) {
        crc ^= buf[i];
        for (k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}
/* crc32_combine: CRC(A||B) = advance(crc(A), len(B)) ^ crc(B),
 * where advance() feeds len(B) zero bytes into the raw CRC
 * register (a GF(2)-linear operator, exponentiated by
 * squaring). Verified against zlib crc32 in host tests. */
static uint32_t crc_advance_byte(uint32_t r){
    int k;
    for (k = 0; k < 8; k++)
        r = (r >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(r & 1u));
    return r;
}
static uint32_t lin_apply(const uint32_t *col, uint32_t x){
    uint32_t r = 0; int i;
    for (i = 0; i < 32; i++)
        if ((x >> i) & 1u) r ^= col[i];
    return r;
}
static uint32_t crc32_combine_(uint32_t crc1, uint32_t crc2,
                               uint32_t len2){
    uint32_t base[32], result[32], tmp[32];
    int i;
    if (!len2) return crc1;
    for (i = 0; i < 32; i++) {
        base[i] = crc_advance_byte(1u << i);
        result[i] = 1u << i;
    }
    while (len2) {
        if (len2 & 1u) {
            for (i = 0; i < 32; i++)
                tmp[i] = lin_apply(base, result[i]);
            memcpy(result, tmp, sizeof(result));
        }
        len2 >>= 1;
        if (!len2) break;
        for (i = 0; i < 32; i++)
            tmp[i] = lin_apply(base, base[i]);
        memcpy(base, tmp, sizeof(base));
    }
    return lin_apply(result, crc1) ^ crc2;
}

static void prog_set_error(const char *msg){
    if (prog_state == PROG_ERROR) return;
    prog_state = PROG_ERROR;
    prog_error_msg = msg;
    log_begin(); log_str("ERROR: "); log_str(msg); log_end();
    msc_led_result(0);
}
static void prog_reset(void){
    prog_state = PROG_RECEIVING;
    prog_size = 0;
    prog_received_sectors = 0;
    prog_crc_expected = prog_crc_readback = 0;
    prog_crc_invalid = 0;
    prog_error_msg = 0;
    prog_interval_count = 0;
    prog_last_log_kb = 0;
    memset(prog_erased_map, 0, sizeof(prog_erased_map));
    memset(prog_crc_nodes, 0, sizeof(prog_crc_nodes));
    memset(prog_window, 0, sizeof(prog_window));
}
/* Insert [start,start+1) sector interval. 1=new, 0=duplicate,
 * -1=interval table full (too disordered). */
static int prog_interval_add(uint32_t start){
    uint32_t i;
    for (i = 0; i < prog_interval_count; i++) {
        uint32_t s = prog_intervals[i].start;
        uint32_t e = s + prog_intervals[i].count;
        if (start >= s && start < e) return 0;
        if (start == e) {                /* extend right */
            prog_intervals[i].count++;
            /* merge with next if now adjacent */
            if (i + 1 < prog_interval_count &&
                prog_intervals[i + 1].start == start + 1) {
                prog_intervals[i].count +=
                    prog_intervals[i + 1].count;
                memmove(&prog_intervals[i + 1],
                        &prog_intervals[i + 2],
                        (prog_interval_count - i - 2) *
                        sizeof(prog_intervals[0]));
                prog_interval_count--;
            }
            return 1;
        }
        if (start + 1 == s) {            /* extend left */
            prog_intervals[i].start = start;
            prog_intervals[i].count++;
            return 1;
        }
        if (start < s) {                 /* insert before i */
            if (prog_interval_count >= PROG_INTERVALS) return -1;
            memmove(&prog_intervals[i + 1], &prog_intervals[i],
                    (prog_interval_count - i) *
                    sizeof(prog_intervals[0]));
            prog_intervals[i].start = start;
            prog_intervals[i].count = 1;
            prog_interval_count++;
            return 1;
        }
    }
    if (prog_interval_count >= PROG_INTERVALS) return -1;
    prog_intervals[prog_interval_count].start = start;
    prog_intervals[prog_interval_count].count = 1;
    prog_interval_count++;
    return 1;
}
static void prog_crc_insert(uint32_t start_sec, uint32_t crc){
    uint32_t i;
    /* merge with adjacent node if any */
    for (i = 0; i < PROG_CRC_NODES; i++) {
        if (!prog_crc_nodes[i].valid) continue;
        if (prog_crc_nodes[i].start + prog_crc_nodes[i].len ==
            start_sec) {
            prog_crc_nodes[i].crc = crc32_combine_(
                prog_crc_nodes[i].crc, crc, SECTOR_SIZE);
            prog_crc_nodes[i].len++;
            return;
        }
        if (start_sec + 1 == prog_crc_nodes[i].start) {
            prog_crc_nodes[i].crc = crc32_combine_(
                crc, prog_crc_nodes[i].crc,
                prog_crc_nodes[i].len * SECTOR_SIZE);
            prog_crc_nodes[i].start = start_sec;
            prog_crc_nodes[i].len++;
            return;
        }
    }
    for (i = 0; i < PROG_CRC_NODES; i++) {
        if (!prog_crc_nodes[i].valid) {
            prog_crc_nodes[i].valid = 1;
            prog_crc_nodes[i].start = start_sec;
            prog_crc_nodes[i].len = 1;
            prog_crc_nodes[i].crc = crc;
            return;
        }
    }
    prog_crc_invalid = 1;                /* tree full */
}
static int prog_block_erased(uint32_t block){
    return (prog_erased_map[block >> 3] >> (block & 7u)) & 1u;
}
static int prog_erase_block(uint32_t block){
    if (prog_block_erased(block)) return 1;
    if (!prog_flash_erase4k(block * PROG_BLOCK)) {
        prog_set_error("sector erase timeout");
        return 0;
    }
    prog_erased_map[block >> 3] |= (uint8_t)(1u << (block & 7u));
    return 1;
}
/* Program one 512B file sector at byte offset. */
static void prog_program_sector(uint32_t offset,
                                const uint8_t *buf){
    uint32_t block = offset / PROG_BLOCK;
    uint32_t len = SECTOR_SIZE;
    int dup;
    if (prog_state != PROG_RECEIVING) return;
    if (offset >= vol_capacity || offset >= PROG_MAX_BYTES) {
        prog_set_error("file offset beyond chip capacity");
        return;
    }
    if (len > vol_capacity - offset) len = vol_capacity - offset;
    dup = prog_interval_add(offset / SECTOR_SIZE);
    if (dup < 0) {
        prog_set_error("too disordered (interval table full)");
        return;
    }
    if (dup == 0) {
        /* Rewrite of an already-programmed sector: identical
         * data is ignored; different data needs block RMW and
         * invalidates the streamed CRC. */
        if (!prog_flash_read(offset, prog_rmw, SECTOR_SIZE)) {
            prog_set_error("flash read timeout");
            return;
        }
        if (!memcmp(prog_rmw, buf, len)) return;
        if (!prog_flash_read(block * PROG_BLOCK, prog_rmw,
                             PROG_BLOCK)) {
            prog_set_error("flash read timeout");
            return;
        }
        memcpy(prog_rmw + (offset % PROG_BLOCK), buf, len);
        prog_erased_map[block >> 3] &=
            (uint8_t)~(1u << (block & 7u));
        if (!prog_erase_block(block)) return;
        {
            uint32_t p;
            for (p = 0; p < PROG_BLOCK; p += 256) {
                uint32_t j; int all_ff = 1;
                for (j = 0; j < 256; j++)
                    if (prog_rmw[p + j] != 0xFF) { all_ff = 0; break; }
                if (!all_ff &&
                    !prog_flash_program(block * PROG_BLOCK + p,
                                        prog_rmw + p, 256)) {
                    prog_set_error("page program timeout");
                    return;
                }
            }
        }
        prog_crc_invalid = 1;
        log_simple("WARNING: sector rewritten with different "
                   "data, CRC verify will fail");
        return;
    }
    if (!prog_erase_block(block)) return;
    /* Erase-ahead: pre-erase next block if file reaches it. */
    if (prog_size && (block + 1) * PROG_BLOCK < prog_size &&
        (block + 1) * PROG_BLOCK < PROG_MAX_BYTES)
        prog_erase_block(block + 1);
    if (prog_state != PROG_RECEIVING) return;
    {
        uint32_t done = 0;
        while (done < len) {
            uint32_t page = 256u - ((offset + done) & 0xFFu);
            if (page > len - done) page = len - done;
            if (!prog_flash_program(offset + done, buf + done,
                                    page)) {
                prog_set_error("page program timeout");
                return;
            }
            done += page;
        }
    }
    prog_received_sectors++;
    prog_crc_insert(offset / SECTOR_SIZE,
                    crc32_update(0, buf, SECTOR_SIZE));
    if ((prog_received_sectors * SECTOR_SIZE) / 262144u >
        prog_last_log_kb) {
        prog_last_log_kb =
            (prog_received_sectors * SECTOR_SIZE) / 262144u;
        log_begin();
        log_str("programming... ");
        log_u32(prog_received_sectors * SECTOR_SIZE / 1024u);
        log_str(" KB received");
        if (prog_size) {
            log_str(" / "); log_u32(prog_size / 1024u);
            log_str(" KB");
        }
        log_end();
    }
}
/* Cluster -> chain index, -1 if not (yet) in chain. */
static int32_t prog_cluster_index(uint32_t cluster){
    uint32_t c = last_cluster, idx = 0, guard;
    if (cluster == last_cluster) return 0;
    for (guard = 0; guard < vol_clusters + 2; guard++) {
        uint32_t next;
        if (c < 2 || c >= vol_clusters + 2) return -1;
        if ((c * 2u) + 1u >= sizeof(fat_ram)) return -1;
        next = get_le16(fat_ram + c * 2u);
        if (next >= 0xFFF8u) return -1;  /* end of chain */
        if (next < 2) return -1;         /* free/bad: not updated */
        idx++;
        if (next == cluster) return (int32_t)idx;
        c = next;
    }
    return -1;
}
static int prog_try_map_sector(uint32_t lba, const uint8_t *buf,
                               int contiguous_fallback){
    uint32_t rel, cluster, off_in_cluster;
    int32_t idx;
    if (lba < vol_data_start) return 1;  /* not data: consumed */
    rel = lba - vol_data_start;
    cluster = 2 + rel / vol_spc;
    off_in_cluster = rel % vol_spc;
    if (cluster == README_CLUSTER || cluster == STATUS_CLUSTER)
        return 1;
    idx = prog_cluster_index(cluster);
    if (idx < 0 && contiguous_fallback &&
        cluster >= last_cluster)
        idx = (int32_t)(cluster - last_cluster);
    if (idx < 0) return 0;               /* mapping unknown */
    {
        uint32_t offset = ((uint32_t)idx * vol_spc +
                           off_in_cluster) * SECTOR_SIZE;
        if (prog_size &&
            offset >= ((prog_size + SECTOR_SIZE - 1) &
                       ~(SECTOR_SIZE - 1u)))
            return 1;                    /* beyond EOF: ignore */
        prog_program_sector(offset, buf);
    }
    return 1;
}
/* Clusters in the file chain if it reaches EOC, else 0. */
static uint32_t prog_chain_clusters(void){
    uint32_t c = last_cluster, n = 0, guard;
    if (c < 2) return 0;
    for (guard = 0; guard < vol_clusters + 2; guard++) {
        uint32_t next;
        if (c < 2 || c >= vol_clusters + 2) return 0;
        if ((c * 2u) + 1u >= sizeof(fat_ram)) return 0;
        n++;
        next = get_le16(fat_ram + c * 2u);
        if (next >= 0xFFF8u) return n;   /* EOC: complete */
        if (next < 2) return 0;          /* free/bad: incomplete */
        c = next;
    }
    return 0;
}
/* Drop buffered sectors that cannot belong to the file, so
 * system/other-file sectors buffered while the start cluster
 * was still unknown (v2.1) are never mis-programmed by the
 * contiguous fallback. mode 0 (during copy): only when the
 * size is known and a complete chain already covers it --
 * before that the chain may still grow into a buffered
 * cluster. mode 1 (finalize): chain complete -> drop every
 * non-chain sector; chain incomplete -> drop sectors whose
 * cluster is FAT-allocated but not in the chain (remaining
 * FAT-free sectors keep the contiguous fallback). */
static void prog_purge_foreign_window(int mode){
    uint32_t i, chain = prog_chain_clusters();
    if (last_cluster < 2) return;
    if (!mode && (!prog_size || !chain ||
        chain * vol_spc * SECTOR_SIZE < prog_size))
        return;
    for (i = 0; i < PROG_WINDOW_SECTORS; i++) {
        uint32_t cluster;
        if (!prog_window[i].valid) continue;
        if (prog_window[i].lba < vol_data_start) {
            prog_window[i].valid = 0;
            continue;
        }
        cluster = 2 + (prog_window[i].lba - vol_data_start) /
                  vol_spc;
        if (cluster == README_CLUSTER ||
            cluster == STATUS_CLUSTER) {
            prog_window[i].valid = 0;
            continue;
        }
        if (prog_cluster_index(cluster) >= 0) continue;
        if (!mode || chain ||
            (cluster * 2u + 1u < sizeof(fat_ram) &&
             get_le16(fat_ram + cluster * 2u) != 0))
            prog_window[i].valid = 0;
    }
}
static void prog_flush_window(int contiguous_fallback){
    int progress = 1;
    while (progress) {
        uint32_t i;
        progress = 0;
        for (i = 0; i < PROG_WINDOW_SECTORS; i++) {
            if (!prog_window[i].valid) continue;
            if (prog_try_map_sector(prog_window[i].lba,
                                    prog_window[i].data,
                                    contiguous_fallback)) {
                prog_window[i].valid = 0;
                progress = 1;
            }
        }
    }
    prog_purge_foreign_window(0);
}
static uint32_t prog_window_used(void){
    uint32_t i, n = 0;
    for (i = 0; i < PROG_WINDOW_SECTORS; i++)
        if (prog_window[i].valid) n++;
    return n;
}
static int prog_window_put(uint32_t lba, const uint8_t *buf){
    uint32_t i;
    for (i = 0; i < PROG_WINDOW_SECTORS; i++) {
        if (prog_window[i].valid && prog_window[i].lba == lba) {
            memcpy(prog_window[i].data, buf, SECTOR_SIZE);
            return 1;
        }
    }
    for (i = 0; i < PROG_WINDOW_SECTORS; i++) {
        if (!prog_window[i].valid) {
            prog_window[i].valid = 1;
            prog_window[i].lba = lba;
            memcpy(prog_window[i].data, buf, SECTOR_SIZE);
            return 1;
        }
    }
    prog_set_error("reorder window overflow (16KB)");
    return 1;
}
/* Data-region sector from write_sector. Returns 1 if consumed
 * by the programmer (skip sector cache). */
static int prog_on_data_sector(uint32_t lba, const uint8_t *buf){
    uint32_t rel, cluster;
    if (prog_state != PROG_RECEIVING || !last_name[0])
        return 0;
    rel = lba - vol_data_start;
    cluster = 2 + rel / vol_spc;
    if (cluster == README_CLUSTER || cluster == STATUS_CLUSTER)
        return 1;
    /* v2.1: dir entry exists but start cluster not yet known
     * (host created FLASH.ROM size=0 cluster=0, writes data,
     * updates size/cluster on close -- 2026-12-17 log). The
     * data cannot be mapped yet, and FAT cannot tell file
     * sectors from system sectors at this point, so buffer
     * everything in the window; prog_on_file flushes what
     * maps once the cluster arrives and
     * prog_purge_foreign_window drops the rest. In v2 these
     * sectors only landed in the 4-sector cache and were
     * lost (finalize FAIL incomplete, received 0). */
    if (last_cluster < 2)
        return prog_window_put(lba, buf);
    if (prog_try_map_sector(lba, buf, 0)) return 1;
    /* Mapping unknown: if FAT says this cluster is allocated
     * to something else (chain ended, entry non-free), it is
     * a system/other file sector: ignore. Otherwise buffer. */
    if (cluster * 2u + 1u < sizeof(fat_ram) &&
        get_le16(fat_ram + cluster * 2u) != 0)
        return 0;
    return prog_window_put(lba, buf);
}
static void prog_on_file(int is_new, uint32_t size){
    if (is_new) {
        prog_reset();
        log_simple("streaming program started (erase-on-write)");
    }
    if (prog_state != PROG_RECEIVING) return;
    if (size) {
        prog_size = size;
        if (size > vol_capacity || size > PROG_MAX_BYTES) {
            prog_set_error("file larger than chip capacity, refused");
            return;
        }
    }
    prog_flush_window(0);
}
static void prog_fail(const char *msg){
    prog_state = PROG_FAIL;
    prog_error_msg = msg;
    log_begin(); log_str("FAIL: "); log_str(msg); log_end();
    msc_led_result(0);
}
void msc_finalize(void){
    uint32_t expected, crc_len, off, crc = 0;
    if (prog_state == PROG_IDLE) {
        log_simple("finalize: no Flash.rom/Flash.bin received");
        return;
    }
    if (prog_state == PROG_PASS || prog_state == PROG_FAIL) {
        log_simple("finalize: already done (drag again to reprogram)");
        return;
    }
    prog_flush_window(0);
    if (prog_window_used())
        prog_purge_foreign_window(1); /* never fallback foreign */
    if (prog_window_used()) {
        log_simple("WARNING: FAT chain incomplete, "
                   "assuming contiguous clusters");
        prog_flush_window(1);
    }
    if (prog_state == PROG_ERROR) {
        prog_fail(prog_error_msg ? prog_error_msg : "error");
        return;
    }
    if (!prog_size) {
        prog_fail("incomplete: file size never finalized by host");
        return;
    }
    expected = (prog_size + SECTOR_SIZE - 1) / SECTOR_SIZE;
    if (prog_window_used() ||
        prog_received_sectors < expected ||
        prog_interval_count != 1 ||
        prog_intervals[0].start != 0 ||
        prog_intervals[0].count < expected) {
        log_begin();
        log_str("received "); log_u32(prog_received_sectors);
        log_str(" of ");      log_u32(expected);
        log_str(" sectors");
        log_end();
        prog_fail("incomplete copy (cancelled/unplugged?)");
        return;
    }
    if (prog_crc_invalid) {
        prog_fail("CRC cannot verify (rewritten sectors)");
        return;
    }
    /* Merge CRC tree into one expected CRC. */
    {
        uint32_t i, nodes = 0;
        prog_crc_expected = 0;
        for (i = 0; i < PROG_CRC_NODES; i++) {
            if (!prog_crc_nodes[i].valid) continue;
            nodes++;
            if (nodes == 1) {
                prog_crc_expected = prog_crc_nodes[i].crc;
            }
        }
        if (nodes != 1) {
            /* merge sorted by start (insertion order may vary):
             * repeatedly combine adjacent pairs */
            int merged = 1;
            while (merged) {
                uint32_t a, b;
                merged = 0;
                for (a = 0; a < PROG_CRC_NODES && !merged; a++) {
                    if (!prog_crc_nodes[a].valid) continue;
                    for (b = 0; b < PROG_CRC_NODES; b++) {
                        if (b == a || !prog_crc_nodes[b].valid)
                            continue;
                        if (prog_crc_nodes[a].start +
                            prog_crc_nodes[a].len ==
                            prog_crc_nodes[b].start) {
                            prog_crc_nodes[a].crc =
                                crc32_combine_(
                                    prog_crc_nodes[a].crc,
                                    prog_crc_nodes[b].crc,
                                    prog_crc_nodes[b].len *
                                    SECTOR_SIZE);
                            prog_crc_nodes[a].len +=
                                prog_crc_nodes[b].len;
                            prog_crc_nodes[b].valid = 0;
                            merged = 1;
                            break;
                        }
                    }
                }
            }
            nodes = 0;
            for (i = 0; i < PROG_CRC_NODES; i++)
                if (prog_crc_nodes[i].valid) {
                    nodes++;
                    prog_crc_expected = prog_crc_nodes[i].crc;
                }
            if (nodes != 1) {
                prog_fail("CRC tree incomplete");
                return;
            }
        }
    }
    crc_len = expected * SECTOR_SIZE;
    if (crc_len > vol_capacity) crc_len = vol_capacity;
    log_begin();
    log_str("verifying "); log_u32(prog_size);
    log_str(" bytes, CRC32 readback...");
    log_end();
    for (off = 0; off < crc_len; off += SECTOR_SIZE) {
        uint32_t n = crc_len - off;
        if (n > SECTOR_SIZE) n = SECTOR_SIZE;
        if (!prog_flash_read(off, prog_rmw, n)) {
            prog_fail("verify read timeout");
            return;
        }
        crc = crc32_update(crc, prog_rmw, n);
    }
    prog_crc_readback = crc;
    log_begin();
    log_str("CRC expected=");
    log_hex8((uint8_t)(prog_crc_expected >> 24));
    log_hex8((uint8_t)(prog_crc_expected >> 16));
    log_hex8((uint8_t)(prog_crc_expected >> 8));
    log_hex8((uint8_t)prog_crc_expected);
    log_str(" readback=");
    log_hex8((uint8_t)(crc >> 24));
    log_hex8((uint8_t)(crc >> 16));
    log_hex8((uint8_t)(crc >> 8));
    log_hex8((uint8_t)crc);
    log_end();
    if (crc == prog_crc_expected) {
        prog_state = PROG_PASS;
        log_simple("PASS: programmed + CRC32 verify OK");
        msc_led_result(1);
    } else {
        prog_fail("CRC32 mismatch");
    }
}

static void gen_sector(uint32_t lba, uint8_t *buf){
    uint32_t i;
    if (lba == 0) { memcpy(buf, boot_sector, SECTOR_SIZE); return; }
    if (lba < vol_root_start) {                 /* FAT1 / FAT2 */
        uint32_t off = ((lba - 1) % vol_fat_sectors) * SECTOR_SIZE;
        if (off + SECTOR_SIZE <= sizeof(fat_ram))
            memcpy(buf, fat_ram + off, SECTOR_SIZE);
        else
            memset(buf, 0, SECTOR_SIZE);
        return;
    }
    if (lba < vol_data_start) {                 /* root dir */
        memcpy(buf, root_ram + (lba - vol_root_start) * SECTOR_SIZE,
               SECTOR_SIZE);
        return;
    }
    /* data region */
    {
        uint32_t rel = lba - vol_data_start;
        uint32_t cluster = 2 + rel / vol_spc;
        uint32_t off_in_cluster = rel % vol_spc;
        if (cluster == STATUS_CLUSTER && off_in_cluster == 0) {
            gen_status(buf);                    /* always fresh */
            return;
        }
        for (i = 0; i < CACHE_SECTORS; i++) {
            if (sector_cache[i].lba == lba) {
                memcpy(buf, sector_cache[i].data, SECTOR_SIZE);
                return;
            }
        }
        if (cluster == README_CLUSTER && off_in_cluster == 0) {
            memset(buf, 0, SECTOR_SIZE);
            memcpy(buf, readme_text, sizeof(readme_text) - 1);
            return;
        }
        memset(buf, 0, SECTOR_SIZE);
    }
}

static void log_summary_if_changed(void){
    if (!last_name[0]) return;
    if (summary_size == last_size &&
        summary_counted == file_data_bytes) return;
    summary_size = last_size;
    summary_counted = file_data_bytes;
    log_begin();
    log_str("summary ");
    log_str(last_name);
    log_str(" size=");    log_u32(last_size);
    log_str(" counted="); log_u32(file_data_bytes);
    log_str(" (streaming)");
    log_end();
}

/* Scan a root-dir sector being written for FLASH.ROM/.BIN. */
static void parse_root_sector(const uint8_t *sec){
    uint32_t i;
    for (i = 0; i < SECTOR_SIZE / 32; i++) {
        const uint8_t *e = sec + i * 32;
        uint8_t attr = e[11];
        const char *disp = 0;
        uint32_t cluster, size;
        if (e[0] == 0x00 || e[0] == 0xE5) continue;
        if ((attr & 0x0Fu) == 0x0Fu) continue;  /* LFN */
        if (attr & 0x18u) continue;             /* label/dir */
        if (!memcmp(e, "FLASH   ROM", 11)) disp = "FLASH.ROM";
        else if (!memcmp(e, "FLASH   BIN", 11)) disp = "FLASH.BIN";
        else continue;                          /* ignore others */
        cluster = get_le16(e + 26) |
                  ((uint32_t)get_le16(e + 20) << 16);
        size = get_le32(e + 28);
        if (!strcmp(last_name, disp) && last_cluster == cluster &&
            last_size == size)
            continue;                           /* no change */
        /* New copy: different name/cluster, or truncated
         * back to 0 after a finished file -> restart.
         * v2.1 exception: same name, still RECEIVING, start
         * cluster transitions 0 -> valid (host created the
         * entry with cluster=0 and only fills it in on
         * close). That is the same copy, not a new one:
         * resetting here would discard the window sectors
         * buffered while the cluster was unknown. */
        {
            int cluster_filled_in =
                !strcmp(last_name, disp) &&
                prog_state == PROG_RECEIVING &&
                last_cluster < 2 && cluster >= 2;
            int is_new = !cluster_filled_in &&
                (strcmp(last_name, disp) ||
                cluster != last_cluster ||
                (size == 0 && last_size > 0) ||
                prog_state == PROG_PASS || prog_state == PROG_FAIL ||
                prog_state == PROG_ERROR);
            if (is_new) {
                file_data_bytes = 0;
                summary_size = 0; summary_counted = 0;
            }
            strcpy(last_name, disp);
            last_cluster = cluster;
            last_size = size;
            prog_on_file(is_new, size);
        }
        log_begin();
        log_str("detected ");
        log_str(disp);
        log_str(" size=");          log_u32(size);
        log_str(" start_cluster="); log_u32(cluster);
        if (cluster >= 2) {
            log_str(" start_lba=");
            log_u32(cluster_first_lba(cluster));
        }
        log_str(" (streaming)");
        log_end();
    }
}

static void write_sector(uint32_t lba, const uint8_t *buf){
    uint32_t i;
    msc_led_toggle();
    if (lba == 0) { memcpy(boot_sector, buf, SECTOR_SIZE); return; }
    if (lba < vol_root_start) {
        uint32_t off = ((lba - 1) % vol_fat_sectors) * SECTOR_SIZE;
        if (off + SECTOR_SIZE <= sizeof(fat_ram))
            memcpy(fat_ram + off, buf, SECTOR_SIZE);
        prog_flush_window(0);   /* chain may now be known */
        return;
    }
    if (lba < vol_data_start) {
        memcpy(root_ram + (lba - vol_root_start) * SECTOR_SIZE,
               buf, SECTOR_SIZE);
        parse_root_sector(buf);
        return;
    }
    /* data region: stream-program file sectors, cache rest */
    total_data_bytes += SECTOR_SIZE;
    if (prog_on_data_sector(lba, buf)) return;
    if (last_name[0] && last_cluster >= 2) {
        uint32_t first = cluster_first_lba(last_cluster);
        uint32_t span = last_size
            ? (last_size + SECTOR_SIZE - 1) / SECTOR_SIZE
            : 0xFFFFFFFFu;      /* size not final yet */
        if (lba >= first && lba - first < span)
            file_data_bytes += SECTOR_SIZE;
    }
    {
        uint32_t rel = lba - vol_data_start;
        uint32_t cluster = 2 + rel / vol_spc;
        if (cluster == STATUS_CLUSTER) return; /* regenerated */
    }
    for (i = 0; i < CACHE_SECTORS; i++)
        if (sector_cache[i].lba == lba) break;
    if (i == CACHE_SECTORS) {
        /* round-robin victim, skipping pinned subdir sectors */
        uint32_t tries;
        i = cache_victim;
        for (tries = 0; tries < CACHE_SECTORS &&
             sector_cache[i].pinned; tries++)
            i = (i + 1) % CACHE_SECTORS;
        cache_victim = (uint8_t)((i + 1) % CACHE_SECTORS);
    }
    sector_cache[i].lba = lba;
    /* Pin subdirectory sectors ("." / ".." entries) so hosts
     * can read back System Volume Information / .Trashes. */
    sector_cache[i].pinned =
        buf[0] == '.' && buf[1] == ' ' && buf[32] == '.' &&
        buf[33] == '.';
    memcpy(sector_cache[i].data, buf, SECTOR_SIZE);
}

/* ---- SCSI ---- */
static void set_sense(uint8_t key, uint8_t asc, uint8_t ascq){
    sense_key = key; sense_asc = asc; sense_ascq = ascq;
    csw_status = 1;
}

enum data_mode { DM_NONE, DM_IN_BUF, DM_IN_SECTORS,
                 DM_OUT_SECTORS, DM_OUT_DISCARD };
static enum data_mode dispatch(const uint8_t *cb){
    uint8_t op = cb[0];
    memset(resp_buf, 0, sizeof(resp_buf));
    switch (op) {
    case 0x00: /* TEST UNIT READY */
        if (ejected) set_sense(0x02, 0x3A, 0x00); /* not ready */
        return DM_NONE;
    case 0x03: { /* REQUEST SENSE */
        resp_buf[0] = 0x70;
        resp_buf[2] = sense_key;
        resp_buf[7] = 10;
        resp_buf[12] = sense_asc;
        resp_buf[13] = sense_ascq;
        sense_key = sense_asc = sense_ascq = 0;
        in_to_send = 18;
        return DM_IN_BUF;
    }
    case 0x12: { /* INQUIRY */
        if (cb[1] & 0x01) {             /* EVPD */
            if (cb[2] == 0x00) {
                resp_buf[3] = 2;
                resp_buf[4] = 0x00; resp_buf[5] = 0x80;
                in_to_send = 6;
            } else if (cb[2] == 0x80) {
                resp_buf[1] = 0x80; resp_buf[3] = 8;
                memcpy(resp_buf + 4, "CH32MSC1", 8);
                in_to_send = 12;
            } else {
                set_sense(0x05, 0x24, 0x00);
                return DM_NONE;
            }
            return DM_IN_BUF;
        }
        resp_buf[1] = 0x80;             /* removable */
        resp_buf[2] = 0x05;             /* SPC-3 */
        resp_buf[3] = 0x02;             /* response format */
        resp_buf[4] = 31;               /* additional length */
        memcpy(resp_buf + 8,  "CH32V307", 8);
        memcpy(resp_buf + 16, "SPI FLASH PROG  ", 16);
        memcpy(resp_buf + 32, "1.00", 4);
        in_to_send = 36;
        return DM_IN_BUF;
    }
    case 0x1A: { /* MODE SENSE(6) */
        uint8_t page = cb[2] & 0x3Fu;
        uint32_t n = 4;
        if (!(cb[1] & 0x08)) {          /* block descriptor */
            put_be32(resp_buf + 4, vol_sectors - 1);
            resp_buf[4] = 0;            /* density */
            resp_buf[10] = (uint8_t)(SECTOR_SIZE >> 8); /* blk len BE24 */
            resp_buf[11] = (uint8_t)SECTOR_SIZE;
            n = 12;
        }
        if (page == 0x08 || page == 0x3F) { /* caching page */
            resp_buf[n] = 0x08; resp_buf[n + 1] = 0x0A;
            n += 12;
        } else if (page != 0x00) {
            set_sense(0x05, 0x24, 0x00);
            return DM_NONE;
        }
        resp_buf[0] = (uint8_t)(n - 1);
        resp_buf[3] = (uint8_t)(n - 4 > 8 ? 8 : (n == 12 ? 8 : 0));
        if (cb[1] & 0x08) resp_buf[3] = 0;
        in_to_send = n;
        return DM_IN_BUF;
    }
    case 0x5A: { /* MODE SENSE(10) */
        uint8_t page = cb[2] & 0x3Fu;
        uint32_t n = 8;
        if (!(cb[1] & 0x08)) {
            put_be32(resp_buf + 8, vol_sectors);
            resp_buf[14] = (uint8_t)(SECTOR_SIZE >> 8); /* blk len BE24 */
            resp_buf[15] = (uint8_t)SECTOR_SIZE;
            n = 16;
            put_be16(resp_buf + 6, 8);
        }
        if (page == 0x08 || page == 0x3F) {
            resp_buf[n] = 0x08; resp_buf[n + 1] = 0x0A;
            n += 12;
        } else if (page != 0x00) {
            set_sense(0x05, 0x24, 0x00);
            return DM_NONE;
        }
        put_be16(resp_buf, (uint16_t)(n - 2));
        in_to_send = n;
        return DM_IN_BUF;
    }
    case 0x1B: { /* START STOP UNIT */
        int start = cb[4] & 0x01, loej = cb[4] & 0x02;
        if (loej && !start) {
            if (!ejected) {
                log_summary_if_changed();
                if (prog_state == PROG_RECEIVING ||
                    prog_state == PROG_ERROR)
                    msc_finalize();
                ejected = 1;
                log_simple("ejected (START STOP) - replug to remount");
            }
        } else if (start) {
            if (ejected) log_simple("loaded (START STOP)");
            ejected = 0;
        }
        return DM_NONE;
    }
    case 0x1E: /* PREVENT/ALLOW MEDIUM REMOVAL */
        prevent_removal = cb[4] & 0x01;
        return DM_NONE;
    case 0x1D: /* SEND DIAGNOSTIC */
        return DM_NONE;
    case 0x23: /* READ FORMAT CAPACITIES */
        resp_buf[3] = 8;
        put_be32(resp_buf + 4, vol_sectors);
        resp_buf[8] = 0x02;             /* formatted media */
        resp_buf[10] = (uint8_t)(SECTOR_SIZE >> 8);
        resp_buf[11] = (uint8_t)SECTOR_SIZE;
        in_to_send = 12;
        return DM_IN_BUF;
    case 0x25: /* READ CAPACITY(10) */
        put_be32(resp_buf, vol_sectors - 1);
        put_be32(resp_buf + 4, SECTOR_SIZE);
        in_to_send = 8;
        return DM_IN_BUF;
    case 0x9E: /* READ CAPACITY(16) via SERVICE ACTION IN */
        if ((cb[1] & 0x1Fu) != 0x10) {
            set_sense(0x05, 0x20, 0x00);
            return DM_NONE;
        }
        put_be32(resp_buf + 4, vol_sectors - 1); /* low 32 of 64 */
        put_be32(resp_buf + 8, SECTOR_SIZE);
        in_to_send = 32;
        return DM_IN_BUF;
    case 0x28: case 0x2A: case 0x2F: { /* READ/WRITE/VERIFY(10) */
        uint32_t lba = get_be32(cb + 2);
        uint32_t count = get_be16(cb + 7);
        if (op == 0x2F && !(cb[1] & 0x02))
            return DM_NONE;             /* verify, no data */
        if (ejected) {
            set_sense(0x02, 0x3A, 0x00);
            return op == 0x28 ? DM_NONE : DM_OUT_DISCARD;
        }
        if (count && (lba >= vol_sectors ||
                      count > vol_sectors - lba)) {
            set_sense(0x05, 0x21, 0x00); /* LBA out of range */
            return op == 0x28 ? DM_NONE : DM_OUT_DISCARD;
        }
        cur_lba = lba; sectors_left = count;
        return op == 0x28 ? DM_IN_SECTORS
               : op == 0x2A ? DM_OUT_SECTORS : DM_OUT_DISCARD;
    }
    case 0x08: case 0x0A: { /* READ(6)/WRITE(6) */
        uint32_t lba = ((uint32_t)(cb[1] & 0x1Fu) << 16) |
                       ((uint32_t)cb[2] << 8) | cb[3];
        uint32_t count = cb[4] ? cb[4] : 256;
        if (ejected || lba >= vol_sectors ||
            count > vol_sectors - lba) {
            if (ejected) set_sense(0x02, 0x3A, 0x00);
            else set_sense(0x05, 0x21, 0x00);
            return op == 0x08 ? DM_NONE : DM_OUT_DISCARD;
        }
        cur_lba = lba; sectors_left = count;
        return op == 0x08 ? DM_IN_SECTORS : DM_OUT_SECTORS;
    }
    case 0x35: /* SYNCHRONIZE CACHE(10) */
        log_summary_if_changed();
        return DM_NONE;
    case 0x15: case 0x55: /* MODE SELECT(6)/(10): accept, discard */
    case 0x42:            /* UNMAP: dry-run, discard list */
    case 0x41:            /* WRITE SAME(10): discard block */
        return DM_OUT_DISCARD;
    default:
        set_sense(0x05, 0x20, 0x00);    /* invalid opcode */
        return DM_NONE;
    }
}

/* ---- BOT plumbing ---- */
static void start_csw(void){
    put_le32(csw_buf, 0x53425355u);     /* "USBS" */
    put_le32(csw_buf + 4, cbw_tag);
    put_le32(csw_buf + 8, cbw_len - xfer_done); /* residue */
    csw_buf[12] = csw_status;
    csw_sent = 0;
    in_flight = 0;
    state = BOT_CSW;
}

static void handle_cbw(void){
    uint8_t cb[16];
    enum data_mode mode;
    msc_led_toggle();
    cbw_tag = get_le32(msc_out_buf + 4);
    cbw_len = get_le32(msc_out_buf + 8);
    cbw_dir_in = (msc_out_buf[12] & 0x80u) != 0;
    memcpy(cb, msc_out_buf + 15, 16);
    csw_status = 0;
    xfer_done = 0;
    in_to_send = 0;
    mode = dispatch(cb);

    if (cbw_len == 0) {
        if (mode != DM_NONE && csw_status == 0)
            set_sense(0x05, 0x24, 0x00);
        start_csw();
        return;
    }
    if (cbw_dir_in) {
        if (mode == DM_IN_BUF) {
            in_src = SRC_BUF;
        } else if (mode == DM_IN_SECTORS) {
            in_src = SRC_SECTORS;
            in_to_send = sectors_left * SECTOR_SIZE;
            sector_off = SECTOR_SIZE;   /* force generation */
        } else {
            in_src = SRC_BUF;           /* short/no data + CSW */
            in_to_send = 0;
            if (csw_status == 0) set_sense(0x05, 0x24, 0x00);
        }
        if (in_to_send > cbw_len) in_to_send = cbw_len;
        in_sent = 0;
        zlp_sent = 0;
        zlp_needed = in_to_send < cbw_len &&
                     (in_to_send % 64u) == 0;
        in_flight = 0;
        state = BOT_DATA_IN;
            /* EP4 stays NAKed until CSW completes */
    } else {
        out_discard = mode != DM_OUT_SECTORS;
        if (mode == DM_IN_BUF || mode == DM_IN_SECTORS) {
            if (csw_status == 0) set_sense(0x05, 0x24, 0x00);
            out_discard = 1;
        }
        out_remaining = cbw_len;
        sector_off = 0;
        state = BOT_DATA_OUT;
            ep4_release();                  /* take WRITE data */
    }
}

static void bot_abort(const char *why){
    log_simple(why);
    state = BOT_IDLE;
    msc_out_ready = 0;
    in_flight = 0;
    ep5_nak();
    ep4_release();
}

/* One BOT step. Returns 1 on progress, 0 when waiting for the
 * host (EP5 IN completion / EP4 OUT packet). */
static int bot_step(void){
    if (bot_reset_log_pending) {
        bot_reset_log_pending = 0;
        log_simple("BOT reset (class request)");
    }
    if (!USBFS_DevConfig) {
        if (state != BOT_IDLE && state != BOT_WAIT_RESET) {
            state = BOT_IDLE;
            msc_out_ready = 0;
            in_flight = 0;
        }
        return 0;
    }
    switch (state) {
    case BOT_IDLE:
        if (!msc_out_ready) return 0;
        if (msc_out_len != 31 ||
            get_le32(msc_out_buf) != 0x43425355u || /* "USBC" */
            (msc_out_buf[13] & 0x0Fu) != 0 ||       /* LUN 0 */
            msc_out_buf[14] == 0 || msc_out_buf[14] > 16) {
            msc_out_ready = 0;
            clear_halt_seen = 0;
            ep4_stall();
            ep5_stall();
            state = BOT_WAIT_RESET;
            log_simple("invalid CBW, stalled (awaiting reset)");
            return 1;
        }
        msc_out_ready = 0;              /* EP4 stays NAKed */
        handle_cbw();
        return 1;
    case BOT_DATA_IN:
        if (in_flight) {
            if (USBFS_Endp_Busy[MSC_EP_IN]) return 0;
            in_flight = 0;
        }
        if (in_sent < in_to_send) {
            uint32_t chunk = in_to_send - in_sent;
            const uint8_t *src;
            if (chunk > 64u) chunk = 64u;
            if (in_src == SRC_BUF) {
                src = resp_buf + in_sent;
            } else {
                if (sector_off >= SECTOR_SIZE) {
                    gen_sector(cur_lba, sector_buf);
                    msc_led_toggle();
                    cur_lba++;
                    if (sectors_left) sectors_left--;
                    sector_off = 0;
                }
                if (chunk > SECTOR_SIZE - sector_off)
                    chunk = SECTOR_SIZE - sector_off;
                src = sector_buf + sector_off;
            }
            if (USBFS_Endp_DataUp(MSC_EP_IN, (uint8_t *)src,
                                  (uint16_t)chunk,
                                  MSC_UEP_CPY_LOAD) == 0) {
                in_flight = 1;
                in_sent += chunk;
                xfer_done += chunk;
                if (in_src == SRC_SECTORS) sector_off += chunk;
                return 1;
            }
            return 0;
        }
        if (zlp_needed && !zlp_sent) {
            if (USBFS_Endp_DataUp(MSC_EP_IN, resp_buf, 0,
                                  MSC_UEP_CPY_LOAD) == 0) {
                zlp_sent = 1;
                in_flight = 1;
                return 1;
            }
            return 0;
        }
        start_csw();
        return 1;
    case BOT_DATA_OUT: {
        uint32_t n, take;
        if (!msc_out_ready) return 0;
        n = msc_out_len;
        take = n > out_remaining ? out_remaining : n;
        xfer_done += take;
        out_remaining -= take;
        if (!out_discard) {
            uint32_t off = 0;
            while (off < take) {
                uint32_t part = SECTOR_SIZE - sector_off;
                if (part > take - off) part = take - off;
                memcpy(sector_buf + sector_off,
                       msc_out_buf + off, part);
                sector_off += part;
                off += part;
                if (sector_off == SECTOR_SIZE) {
                    if (sectors_left) {
                        write_sector(cur_lba, sector_buf);
                        cur_lba++;
                        sectors_left--;
                    }
                    sector_off = 0;
                }
            }
        }
        msc_out_ready = 0;
        if (out_remaining == 0) {
            if (!out_discard && sectors_left && csw_status == 0)
                set_sense(0x05, 0x24, 0x00); /* short WRITE */
            start_csw();                /* EP4 stays NAKed */
        } else {
            ep4_release();
        }
        return 1;
    }
    case BOT_CSW:
        if (in_flight) {
            if (USBFS_Endp_Busy[MSC_EP_IN]) return 0;
            in_flight = 0;
            state = BOT_IDLE;
            ep4_release();              /* ready for next CBW */
            return 1;
        }
        if (!csw_sent &&
            USBFS_Endp_DataUp(MSC_EP_IN, csw_buf, 13,
                              MSC_UEP_CPY_LOAD) == 0) {
            csw_sent = 1;
            in_flight = 1;
            return 1;
        }
        return 0;
    case BOT_WAIT_RESET:
        return 0;                       /* reset/clear-halt frees */
    }
    return 0;
}

/* Service the BOT machine in bursts from the main loop: the
 * main loop ticks ~1ms, which would otherwise cap MSC at one
 * 64B packet per ms (64KB/s). Burst up to 4096 progress steps
 * (~256KB) per call, yield after 5ms without progress so CDC
 * stays responsive, abort a transfer stalled >10s. */
static uint32_t no_progress_us;
void msc_poll(void){
    int steps;
    for (steps = 0; steps < 4096; steps++) {
        if (bot_step()) {
            no_progress_us = 0;
            if (state == BOT_IDLE && !msc_out_ready) return;
            continue;
        }
        if (state == BOT_IDLE || state == BOT_WAIT_RESET ||
            !USBFS_DevConfig)
            return;
        Delay_Us(50);
        no_progress_us += 50;
        if (no_progress_us >= 10000000u) {
            no_progress_us = 0;
            bot_abort("BOT transfer timeout, reset");
            return;
        }
        if (no_progress_us >= 5000u) return; /* yield to CDC */
    }
}

void msc_on_bus_reset(void){
    if (prog_state == PROG_RECEIVING) {
        prog_state = PROG_FAIL;
        prog_error_msg = "incomplete: unplugged/reset mid-copy";
        msc_led_result(0);
    }
    state = BOT_IDLE;
    msc_out_ready = 0;
    in_flight = 0;
    ejected = 0;                        /* replug remounts */
    sense_key = sense_asc = sense_ascq = 0;
}

void msc_bot_reset(void){
    state = BOT_IDLE;
    msc_out_ready = 0;
    in_flight = 0;
    ep5_nak();
    ep4_release();
    bot_reset_log_pending = 1; /* log from msc_poll, not ISR */
}

void msc_on_clear_halt(uint8_t ep_addr){
    if (ep_addr == MSC_EP_OUT) clear_halt_seen |= 1;
    if (ep_addr == (MSC_EP_IN | 0x80u)) clear_halt_seen |= 2;
    if (state == BOT_WAIT_RESET && clear_halt_seen == 3) {
        state = BOT_IDLE;
        ep4_release();
        ep5_nak();
    }
}

void msc_print_status(void){
    log_begin();
    log_str("vol ");
    log_u32(vol_capacity >> 20);
    log_str("MB sectors=");  log_u32(vol_sectors);
    log_str(" spc=");        log_u32(vol_spc);
    log_str(" fat_sec=");    log_u32(vol_fat_sectors);
    log_str(" data_lba=");   log_u32(vol_data_start);
    log_str(" clusters=");   log_u32(vol_clusters);
    log_end();
    log_begin();
    log_str("JEDEC ");
    log_hex8(jedec_id[0]); log_str(" ");
    log_hex8(jedec_id[1]); log_str(" ");
    log_hex8(jedec_id[2]);
    log_str(ejected ? " EJECTED" : " READY");
    if (prevent_removal) log_str(" prevent-removal");
    if (capacity_fallback) log_str(" (capacity fallback)");
    log_end();
    if (last_name[0]) {
        log_begin();
        log_str("last ");
        log_str(last_name);
        log_str(" size=");    log_u32(last_size);
        log_str(" cluster="); log_u32(last_cluster);
        log_str(" counted="); log_u32(file_data_bytes);
        log_end();
    } else {
        log_simple("no Flash.rom/Flash.bin detected yet");
    }
    log_begin();
    log_str("prog ");
    log_str(prog_state == PROG_IDLE ? "IDLE" :
            prog_state == PROG_RECEIVING ? "RECEIVING" :
            prog_state == PROG_PASS ? "PASS" :
            prog_state == PROG_FAIL ? "FAIL" : "ERROR");
    log_str(" size=");     log_u32(prog_size);
    log_str(" received_sectors="); log_u32(prog_received_sectors);
    if (prog_error_msg) { log_str(" err="); log_str(prog_error_msg); }
    log_end();
}
