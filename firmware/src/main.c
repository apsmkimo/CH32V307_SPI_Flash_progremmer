#include <stdint.h>
#include "board.h"
/* Bring-up v15 (hardware basis: v13 alternating PA15/PB4 confirmed
 * 2026-12-16; v15 only lengthens the delay to ~1 s per phase).
 *
 * Lessons from bring-up debugging on the YD-CH32V307VCT6 + clone WCH-Link:
 * - Delay is a register-only loop; main() makes no stack accesses.
 *   Earlier builds that wrote the delay counter to the stack lit the
 *   first LED and then stopped.
 * - Linker RAM is 32K so the stack top (0x20008000) is valid under both
 *   32K and 64K SRAM option-byte configurations.
 * - Flashing recipe for this setup: do NOT use Erase All in
 *   WCH-LinkUtility; MounRiver flashing + read-protect lock was the
 *   user's verified path for execution. See docs/pinmap.md for pins. */
#define RCC_APB2ENR (*(volatile uint32_t *)(0x40021000u + 0x18u))
#define AFIO_PCFR1  (*(volatile uint32_t *)(0x40010000u + 0x04u))
static inline void delay_reg(uint32_t n){
    __asm volatile ("1: addi %0, %0, -1\n\tbnez %0, 1b" : "+r"(n));
}
static void pin_out(uint32_t base,int pin){
    volatile uint32_t *cr=(volatile uint32_t*)(base+(pin<8?0:4));
    int sh=(pin&7)*4; *cr=(*cr&~(0xFu<<sh))|(0x2u<<sh);
}
static void pin_set(uint32_t base,int pin,int v){
    *(volatile uint32_t*)(base+(v?0x10u:0x14u))=(1u<<pin);
}
int main(void){
    RCC_APB2ENR |= 0x1u|(1u<<2)|(1u<<3); /* AFIO + GPIOA + GPIOB */
    AFIO_PCFR1=(AFIO_PCFR1&0xF0FFFFFFu)|0x02000000u; /* JTAG off, SWD on */
    pin_out(LED_RED_PORT,LED_RED_PIN);
    pin_out(LED_BLUE_PORT,LED_BLUE_PIN);
    for(;;){
        pin_set(LED_RED_PORT,LED_RED_PIN,1);
        pin_set(LED_BLUE_PORT,LED_BLUE_PIN,0);
        delay_reg(4000000u); /* ~1 s at default 8 MHz HSI */
        pin_set(LED_RED_PORT,LED_RED_PIN,0);
        pin_set(LED_BLUE_PORT,LED_BLUE_PIN,1);
        delay_reg(4000000u);
    }
    return 0;
}
