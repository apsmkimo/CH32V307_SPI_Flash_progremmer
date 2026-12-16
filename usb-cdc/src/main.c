/* USB CDC echo bring-up for YD-CH32V307VCT6 (USBFS, PA11/PA12).
 * Based on WCH EVT USBFS SimulateCDC example; UART bridge replaced
 * with echo. LED status (no UART connected):
 *   red PA15 slow blink        = waiting for enumeration/config
 *   blue PB4 solid + red off   = configured (COM port present)
 *   blue toggles per packet    = echo activity
 * On DTR assert (terminal opens port) a banner is sent once. */
#include "ch32v30x.h"
#include "ch32v30x_usbfs_device.h"
#include "cdc_echo.h"
#include <string.h>
/* Minimal libc bits (no SDK libc in this build) */
void *memcpy(void *d, const void *s, size_t n){
    uint8_t *dd=d; const uint8_t *ss=s;
    while(n--) *dd++=*ss++;
    return d;
}
void *memset(void *d, int v, size_t n){
    uint8_t *dd=d; while(n--) *dd++=(uint8_t)v; return d;
}

static inline void delay_reg(uint32_t n){
    __asm volatile ("1: addi %0, %0, -1\n\tbnez %0, 1b" : "+r"(n));
}
/* Approx delays at 96MHz SYSCLK (2 instr/iter). Only used for LED
 * pacing and the 10us USB reset pulse; precision not critical. */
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
    /* JTAG off, SWD on: frees PA15/PB4 as GPIO (bring-up verified) */
    AFIO->PCFR1 = (AFIO->PCFR1 & 0xF0FFFFFFu) | 0x02000000u;
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_Pin = LED_RED_PIN;  GPIO_Init(LED_RED_PORT, &g);
    g.GPIO_Pin = LED_BLUE_PIN; GPIO_Init(LED_BLUE_PORT, &g);
    GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
    GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
}

static const char banner[] =
    "\r\nCH32V307 USB CDC echo ready - type to echo.\r\n";

int main(void){
    uint32_t tick = 0;
    uint8_t blue = 0;
    SystemCoreClockUpdate();
    led_init();
    USBFS_RCC_Init();
    USBFS_Device_Init(ENABLE);
    for(;;){
        /* Banner on terminal open (DTR), retry until EP3 accepts */
        if (cdc_banner_req && USBFS_DevConfig) {
            if (USBFS_Endp_DataUp(DEF_UEP3, (uint8_t *)banner,
                                  (uint16_t)(sizeof(banner) - 1),
                                  DEF_UEP_CPY_LOAD) == 0)
                cdc_banner_req = 0;
        }
        /* Echo one packet per loop iteration */
        if (cdc_rx_tail != cdc_rx_head && USBFS_DevConfig) {
            uint8_t len = cdc_rx_len[cdc_rx_tail];
            if (USBFS_Endp_DataUp(DEF_UEP3,
                                  (uint8_t *)cdc_rx_buf[cdc_rx_tail],
                                  len, DEF_UEP_CPY_LOAD) == 0) {
                cdc_rx_tail = (uint8_t)((cdc_rx_tail + 1) &
                                        (CDC_ECHO_PACKETS - 1));
                blue ^= 1;
                if (blue) GPIO_SetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                else      GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
            }
        }
        /* LED status, paced by register delay (~1ms per tick) */
        delay_reg(24000u);
        if (++tick >= 500) {           /* ~0.5s */
            tick = 0;
            if (USBFS_DevConfig) {
                GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
                if (cdc_rx_tail == cdc_rx_head) {
                    blue = 1;
                    GPIO_SetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                }
            } else {
                GPIO_ResetBits(LED_BLUE_PORT, LED_BLUE_PIN);
                blue = 0;
                if (GPIO_ReadOutputDataBit(LED_RED_PORT, LED_RED_PIN))
                    GPIO_ResetBits(LED_RED_PORT, LED_RED_PIN);
                else
                    GPIO_SetBits(LED_RED_PORT, LED_RED_PIN);
            }
        }
    }
}
