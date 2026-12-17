/* USBFS composite CDC+MSC drag-drop v2.1 (streaming) for
 * YD-CH32V307VCT6, based on hardware-proven SPI test v3.
 * CDC COM (EP1/2/3) + MSC drive (EP4 OUT/EP5 IN) on the
 * Full-Speed port (PA11/12). Virtual FAT16 sized from the
 * JEDEC capacity byte at boot; dragging Flash.rom/Flash.bin
 * is stream-programmed (erase-on-write, CRC verify on
 * eject or CDC 'f').
 * SPI1 erase/write/verify test (t/T) kept from v3.
 * Stage 1: 3.3V SPI NOR only, direct wiring, no level shifter yet.
 * PA4=CS(GPIO) PA5=SCK PA6=MISO PA7=MOSI; WP#/HOLD# to 3.3V.
 * Hardware-confirmed chip: Macronix C2 20 1A (MX25L51245G /
 * MX66L51235F family, 512Mbit/64MB, 3.3V). CDC: i=JEDEC ID,
 * r=read 16B@0, t/T=erase+write+verify test (two-step confirm),
 * ?=help, every received char echoes.
 * 4-byte-address opcodes (Macronix/JEDEC standard, no EN4B mode
 * switch needed): READ4B 0x13, PP4B 0x12, SE4B 0x21 (4KB sector).
 * Test sector 0x3FFF000 = last 4KB sector of the 64MB chip.
 * LED: red PA15 slow blink=waiting, toggles per SPI command;
 * blue PB4 solid=configured, toggles per RX packet.
 * v2 fix: v1 sent a 90-byte banner in one USBFS_Endp_DataUp call
 * into the 64-byte EP3 buffer (TLEN>wMaxPacketSize), wedging EP3
 * busy so all later TX (echo/commands) silently failed. All TX
 * now goes through cdc_send(), chunked to <=64 bytes, and the
 * banner/prompt no longer depends on DTR. */
#include "ch32v30x.h"
#include "ch32v30x_usbfs_device.h"
#include "cdc_echo.h"
#include <string.h>
void *memcpy(void *d, const void *s, size_t n){
    uint8_t *dd=d; const uint8_t *ss=s;
    while(n--) *dd++=*ss++;
    return d;
}
void *memmove(void *d, const void *s, size_t n){
    uint8_t *dd=d; const uint8_t *ss=s;
    if (dd < ss) { while(n--) *dd++=*ss++; }
    else { dd+=n; ss+=n; while(n--) *--dd=*--ss; }
    return d;
}
void *memset(void *d, int v, size_t n){
    uint8_t *dd=d; while(n--) *dd++=(uint8_t)v; return d;
}
int memcmp(const void *a, const void *b, size_t n){
    const uint8_t *aa=a, *bb=b;
    while(n--){ if(*aa!=*bb) return *aa-*bb; aa++; bb++; }
    return 0;
}
int strcmp(const char *a, const char *b){
    while(*a && *a==*b){ a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}
char *strcpy(char *d, const char *s){
    char *r=d; while((*d++=*s++)){} return r;
}
static inline void delay_reg(uint32_t n){
    __asm volatile ("1: addi %0, %0, -1\n\tbnez %0, 1b" : "+r"(n));
}
void Delay_Us(uint32_t n){ delay_reg(n * 24u); }
void Delay_Ms(uint32_t n){ while(n--) delay_reg(24000u); }

#define LED_RED_PORT  GPIOA
#define LED_RED_PIN   GPIO_Pin_15
#define LED_BLUE_PORT GPIOB
#define LED_BLUE_PIN  GPIO_Pin_4

static void led_init(void){
    GPIO_InitTypeDef g = {0};
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB |
                           RCC_APB2Periph_AFIO, ENABLE);
    AFIO->PCFR1 = (AFIO->PCFR1 & 0xF0FFFFFFu) | 0x02000000u;
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Pin = LED_RED_PIN;  GPIO_Init(LED_RED_PORT, &g);
    g.GPIO_Pin = LED_BLUE_PIN; GPIO_Init(LED_BLUE_PORT, &g);
    GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
    GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
}

/* SPI1 mode 0, MSB first, BR=011 -> PCLK2/16 (~6MHz @96MHz) */
#define FLASH_CS_PORT GPIOA
#define FLASH_CS_PIN  GPIO_Pin_4
static void spi1_init(void){
    GPIO_InitTypeDef g = {0};
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_SPI1,
                           ENABLE);
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Pin = FLASH_CS_PIN;
    GPIO_Init(FLASH_CS_PORT, &g);
    GPIO_SetBits(FLASH_CS_PORT, FLASH_CS_PIN);
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    g.GPIO_Pin = GPIO_Pin_5 | GPIO_Pin_7;
    GPIO_Init(GPIOA, &g);
    g.GPIO_Mode = GPIO_Mode_IPU;
    g.GPIO_Pin = GPIO_Pin_6;
    GPIO_Init(GPIOA, &g);
    SPI1->CTLR1 = 0;
    SPI1->CTLR1 = SPI_CTLR1_MSTR | SPI_CTLR1_SSM | SPI_CTLR1_SSI |
                  (3u << 3) | SPI_CTLR1_SPE;
}
static uint8_t spi1_xfer(uint8_t out){
    uint32_t guard = 100000u;
    while (!(SPI1->STATR & SPI_STATR_TXE) && --guard) { }
    SPI1->DATAR = out;
    guard = 100000u;
    while (!(SPI1->STATR & SPI_STATR_RXNE) && --guard) { }
    return (uint8_t)SPI1->DATAR;
}
static void flash_cs(int active){
    if (active) GPIO_ResetBits(FLASH_CS_PORT, FLASH_CS_PIN);
    else        GPIO_SetBits(FLASH_CS_PORT, FLASH_CS_PIN);
    Delay_Us(2);
}

static void cdc_send(const char *s, uint16_t len){
    uint32_t guard = 2000u;
    while (len && guard--) {
        uint16_t chunk = len > 64u ? 64u : len;
        if (USBFS_Endp_DataUp(DEF_UEP3, (uint8_t *)s, chunk,
                              DEF_UEP_CPY_LOAD) == 0) {
            s += chunk;
            len = (uint16_t)(len - chunk);
        } else Delay_Us(100);
    }
}
static void cdc_puts(const char *s){
    uint16_t n = 0;
    while (s[n]) n++;
    cdc_send(s, n);
}
void msc_cdc_log(const char *s){ cdc_puts(s); }
static void cdc_hex8(uint8_t v){
    static const char hex[] = "0123456789ABCDEF";
    char buf[2] = { hex[v >> 4], hex[v & 0x0Fu] };
    cdc_send(buf, 2);
}

static void cmd_jedec_id(void){
    uint8_t id[3], status;
    flash_cs(1);
    spi1_xfer(0x9F);
    id[0] = spi1_xfer(0xFF);
    id[1] = spi1_xfer(0xFF);
    id[2] = spi1_xfer(0xFF);
    flash_cs(0);
    flash_cs(1);
    spi1_xfer(0x05);
    status = spi1_xfer(0xFF);
    flash_cs(0);
    cdc_puts("JEDEC ID: ");
    cdc_hex8(id[0]); cdc_puts(" ");
    cdc_hex8(id[1]); cdc_puts(" ");
    cdc_hex8(id[2]);
    cdc_puts("  Status: ");
    cdc_hex8(status);
    cdc_puts("\r\n");
    if (id[0] == 0xFF && id[1] == 0xFF && id[2] == 0xFF)
        cdc_puts("FF FF FF = no chip responding: check CS/SCK/MISO/MOSI, VCC 3.3V, WP#/HOLD# high.\r\n");
    else if (id[0] == 0x00 && id[1] == 0x00 && id[2] == 0x00)
        cdc_puts("00 00 00 = MISO stuck low: check MISO wiring / shorts.\r\n");
}
static void cmd_read16(void){
    uint8_t i, data[16];
    flash_cs(1);
    spi1_xfer(0x13);              /* READ4B */
    spi1_xfer(0x00); spi1_xfer(0x00);
    spi1_xfer(0x00); spi1_xfer(0x00);
    for (i = 0; i < 16; i++) data[i] = spi1_xfer(0xFF);
    flash_cs(0);
    cdc_puts("00000000: ");
    for (i = 0; i < 16; i++) {
        cdc_hex8(data[i]);
        cdc_puts(i == 15 ? "\r\n" : " ");
    }
}


/* ---- erase/write/verify test (t = warn, T = run) ---- */
#define TEST_ADDR 0x3FFF000u   /* last 4KB sector of 64MB chip */
static uint8_t test_armed = 0;
static uint8_t red_state = 0;
static void red_toggle(void){
    red_state ^= 1;
    if (red_state) GPIO_SetBits(LED_RED_PORT, LED_RED_PIN);
    else           GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
}
void msc_led_toggle(void){ red_toggle(); }
static void flash_cmd_addr(uint8_t cmd, uint32_t addr){
    flash_cs(1);
    spi1_xfer(cmd);
    spi1_xfer((uint8_t)(addr >> 24));
    spi1_xfer((uint8_t)(addr >> 16));
    spi1_xfer((uint8_t)(addr >> 8));
    spi1_xfer((uint8_t)addr);
}
static uint8_t flash_status(void){
    uint8_t st;
    flash_cs(1);
    spi1_xfer(0x05);
    st = spi1_xfer(0xFF);
    flash_cs(0);
    return st;
}
static void flash_wren(void){
    flash_cs(1);
    spi1_xfer(0x06);
    flash_cs(0);
    red_toggle();
}
/* Poll WIP (status bit0) until clear; timeout in ms. 1=ok 0=timeout */
static int flash_wait_ready(uint32_t timeout_ms){
    while (timeout_ms--) {
        if ((flash_status() & 0x01u) == 0) return 1;
        Delay_Ms(1);
    }
    return (flash_status() & 0x01u) == 0;
}
static uint8_t pattern_byte(uint32_t addr, int invert){
    uint8_t v = (uint8_t)(addr ^ (addr >> 8) ^ 0xA5u);
    return invert ? (uint8_t)~v : v;
}
/* Read len bytes at addr, compare to pattern (or 0xFF if erased=1).
 * Returns -1 on match, else first mismatch offset. */
static int verify_region(uint32_t addr, uint32_t len, int invert,
                         int erased){
    uint32_t i;
    flash_cmd_addr(0x13, addr);   /* READ4B */
    for (i = 0; i < len; i++) {
        uint8_t got = spi1_xfer(0xFF);
        uint8_t want = erased ? 0xFFu
                              : pattern_byte(addr + i, invert);
        if (got != want) {
            flash_cs(0);
            cdc_puts("  mismatch @+0x");
            cdc_hex8((uint8_t)(i >> 8)); cdc_hex8((uint8_t)i);
            cdc_puts(" got "); cdc_hex8(got);
            cdc_puts(" want "); cdc_hex8(want);
            cdc_puts("\r\n");
            return (int)i;
        }
    }
    flash_cs(0);
    red_toggle();
    return -1;
}
static void program_page(uint32_t addr, int invert){
    uint32_t i;
    flash_wren();
    flash_cmd_addr(0x12, addr);   /* PP4B */
    for (i = 0; i < 256; i++)
        spi1_xfer(pattern_byte(addr + i, invert));
    flash_cs(0);
    red_toggle();
}
static void cmd_test_run(void){
    cdc_puts("TEST start: sector 0x3FFF000 (last 4KB of 64MB)\r\n");
    flash_wren();
    cdc_puts("1) WREN + SE4B erase...\r\n");
    flash_cmd_addr(0x21, TEST_ADDR);  /* SE4B */
    flash_cs(0);
    red_toggle();
    if (!flash_wait_ready(2000)) {
        cdc_puts("FAIL: erase WIP timeout (2s)\r\n");
        return;
    }
    cdc_puts("2) erase done, verify all FF (4KB)...\r\n");
    if (verify_region(TEST_ADDR, 4096, 0, 1) >= 0) {
        cdc_puts("FAIL: sector not erased\r\n");
        return;
    }
    cdc_puts("3) erased OK, program page0 pattern...\r\n");
    program_page(TEST_ADDR, 0);
    if (!flash_wait_ready(1000)) {
        cdc_puts("FAIL: program WIP timeout (1s)\r\n");
        return;
    }
    cdc_puts("4) verify page0...\r\n");
    if (verify_region(TEST_ADDR, 256, 0, 0) >= 0) {
        cdc_puts("FAIL: page0 verify\r\n");
        return;
    }
    cdc_puts("5) page0 OK, program page1 inverted @+0x100...\r\n");
    program_page(TEST_ADDR + 0x100u, 1);
    if (!flash_wait_ready(1000)) {
        cdc_puts("FAIL: program WIP timeout (1s)\r\n");
        return;
    }
    cdc_puts("6) verify page1...\r\n");
    if (verify_region(TEST_ADDR + 0x100u, 256, 1, 0) >= 0) {
        cdc_puts("FAIL: page1 verify\r\n");
        return;
    }
    cdc_puts("PASS: erase + program x2 + verify OK\r\n");
}
static void cmd_test(char c){
    if (c == 't') {
        test_armed = 1;
        cdc_puts("WARNING: test ERASES sector 0x3FFF000 "
                 "(last 4KB of 64MB chip) and writes patterns.\r\n"
                 "Press T (capital) to run, any other key cancels.\r\n");
    } else {  /* 'T' */
        if (!test_armed) {
            cdc_puts("Press t first to arm the test.\r\n");
            return;
        }
        test_armed = 0;
        cmd_test_run();
    }
}

/* ---- MSC streaming programmer flash callbacks ---- */
static int led_result = -1;   /* -1 none, 1 PASS, 0 FAIL */
void msc_led_result(int pass){ led_result = pass; }
int prog_flash_erase4k(uint32_t addr){
    flash_wren();
    flash_cmd_addr(0x21, addr);       /* SE4B */
    flash_cs(0);
    return flash_wait_ready(2000);
}
int prog_flash_program(uint32_t addr, const uint8_t *buf,
                       uint32_t len){
    uint32_t i;
    flash_wren();
    flash_cmd_addr(0x12, addr);       /* PP4B */
    for (i = 0; i < len; i++) spi1_xfer(buf[i]);
    flash_cs(0);
    return flash_wait_ready(100);
}
int prog_flash_read(uint32_t addr, uint8_t *buf, uint32_t len){
    uint32_t i;
    flash_cmd_addr(0x13, addr);       /* READ4B */
    for (i = 0; i < len; i++) buf[i] = spi1_xfer(0xFF);
    flash_cs(0);
    return 1;
}

static const char banner[] =
    "\r\nCH32V307 CDC+MSC v2.1 ready (streaming programmer). "
    "Drive=FLASH PROG, drag Flash.rom/Flash.bin, eject to verify. "
    "i=JEDEC, r=read 16B, m=status, f=finalize, t/T=test, ?=help.\r\n";
static const char prompt[] = "ready: i/r/m/f/t/? >\r\n";
static const char help[] =
    "i=JEDEC ID+status, r=read 16B @0 (READ4B), m=MSC status, "
    "t=arm test (warn), T=run erase+write+verify @0x3FFF000, "
    "f=finalize+CRC verify, other keys echo. Drag Flash.rom "
    "to stream-program, eject to verify.\r\n";

int main(void){
    uint32_t tick = 0, prompt_ms = 0;
    uint8_t blue = 0, red = 0, banner_sent = 0, seen_rx = 0;
    SystemCoreClockUpdate();
    led_init();
    spi1_init();
    {
        /* Size the virtual FAT16 volume from JEDEC capacity
         * byte (0x1A -> 2^26 = 64MB). Fallback 64MB if the
         * ID looks absent/implausible; clamp above 512MB
         * (FAT16 cluster/FAT-RAM limits of v1). */
        uint8_t id[3];
        uint32_t capacity;
        int fallback = 0;
        Delay_Ms(10);
        flash_cs(1);
        spi1_xfer(0x9F);
        id[0] = spi1_xfer(0xFF);
        id[1] = spi1_xfer(0xFF);
        id[2] = spi1_xfer(0xFF);
        flash_cs(0);
        if ((id[0] == 0xFF && id[1] == 0xFF && id[2] == 0xFF) ||
            (id[0] == 0x00 && id[1] == 0x00 && id[2] == 0x00) ||
            id[2] < 0x16) { /* <4MB: FAT16 cluster count too low */
            capacity = 64u * 1024u * 1024u;
            fallback = 1;
        } else if (id[2] > 0x1D) {
            capacity = 512u * 1024u * 1024u;
            fallback = 1;
        } else {
            capacity = 1u << id[2];
        }
        msc_init(capacity, id, fallback);
    }
    USBFS_RCC_Init();
    USBFS_Device_Init(ENABLE);
    for(;;){
        msc_poll();
        /* RX: blue toggles per packet (diag11 pattern), echo every
         * char, then run command for i/r/? */
        if (cdc_rx_tail != cdc_rx_head && USBFS_DevConfig) {
            uint8_t len = cdc_rx_len[cdc_rx_tail];
            uint8_t i;
            seen_rx = 1;
            blue ^= 1;
            if (blue) GPIO_SetBits(LED_BLUE_PORT, LED_BLUE_PIN);
            else      GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
            for (i = 0; i < len; i++) {
                char c = (char)cdc_rx_buf[cdc_rx_tail][i];
                if (c == '\r' || c == '\n') continue;
                cdc_send(&c, 1);
                cdc_puts("\r\n");
                if (c == 't' || c == 'T') {
                    red_toggle();
                    cmd_test(c);
                }
                else if (c == 'i' || c == 'I' || c == 'r' || c == 'R') {
                    test_armed = 0;
                    red ^= 1;
                    if (red) GPIO_SetBits(LED_RED_PORT, LED_RED_PIN);
                    else     GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
                    if (c == 'i' || c == 'I') cmd_jedec_id();
                    else                      cmd_read16();
                }
                else if (c == 'm' || c == 'M') {
                    test_armed = 0;
                    msc_print_status();
                }
                else if (c == 'f' || c == 'F') {
                    test_armed = 0;
                    msc_finalize();
                }
                else if (c == '?') { test_armed = 0; cdc_puts(help); }
                else test_armed = 0;
            }
            cdc_rx_tail = (uint8_t)((cdc_rx_tail + 1) &
                                    (CDC_ECHO_PACKETS - 1));
        }
        delay_reg(24000u);            /* ~1ms tick @96MHz */
        if (++tick >= 500) {          /* ~0.5s */
            tick = 0;
            if (USBFS_DevConfig) {
                if (led_result == 0) {   /* FAIL: red blink */
                    red ^= 1;
                    if (red) GPIO_SetBits(LED_RED_PORT, LED_RED_PIN);
                    else GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
                } else if (led_result == 1) { /* PASS: blue solid */
                    GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
                    blue = 1;
                    GPIO_SetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                }
                if (!banner_sent) {
                    /* Chunked via cdc_puts, no DTR dependency */
                    cdc_puts(banner);
                    banner_sent = 1;
                }
                if (cdc_rx_tail == cdc_rx_head && blue == 0) {
                    /* keep blue solid when idle-configured; RX
                     * toggle above may have turned it off */
                    blue = 1;
                    GPIO_SetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                }
            } else {
                banner_sent = 0;
                GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                blue = 0;
                red ^= 1;
                if (red) GPIO_SetBits(LED_RED_PORT, LED_RED_PIN);
                else     GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
            }
        }
        /* Prompt every ~5s until first RX */
        if (USBFS_DevConfig && banner_sent && !seen_rx) {
            if (++prompt_ms >= 5000) {
                prompt_ms = 0;
                cdc_puts(prompt);
            }
        } else {
            prompt_ms = 0;
        }
    }
}
