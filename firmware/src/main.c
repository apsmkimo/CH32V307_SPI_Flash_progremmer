#include <stdint.h>
#include "board.h"

/* CH32V307 register map (STM32F1-style APB peripherals) */
#define RCC_BASE        0x40021000u
#define RCC_APB2ENR     (*(volatile uint32_t *)(RCC_BASE + 0x18u))
#define RCC_APB2ENR_IOPAEN (1u << 2)
#define RCC_APB2ENR_USART1EN (1u << 14)

#define GPIOA_BASE      0x40010800u
#define GPIO_CRH(base)  (*(volatile uint32_t *)((base) + 0x04u))
#define GPIO_CRL(base)  (*(volatile uint32_t *)((base) + 0x00u))
#define GPIO_BSHR(base) (*(volatile uint32_t *)((base) + 0x10u))
#define GPIO_BRR(base)  (*(volatile uint32_t *)((base) + 0x14u))

#define USART1_BASE     0x40013800u
#define USART_SR        (*(volatile uint32_t *)(USART1_BASE + 0x00u))
#define USART_DR        (*(volatile uint32_t *)(USART1_BASE + 0x04u))
#define USART_BRR       (*(volatile uint32_t *)(USART1_BASE + 0x08u))
#define USART_CR1       (*(volatile uint32_t *)(USART1_BASE + 0x0Cu))

static void delay(volatile uint32_t n) { while (n--) { __asm volatile ("nop"); } }

static void led_init(void) {
    RCC_APB2ENR |= LED_RCC_APB2EN;
    if (LED_PIN < 8) {
        uint32_t shift = LED_PIN * 4u;
        GPIO_CRL(LED_GPIO_BASE) = (GPIO_CRL(LED_GPIO_BASE) & ~(0xFu << shift)) | (0x2u << shift);
    } else {
        uint32_t shift = (LED_PIN - 8u) * 4u;
        GPIO_CRH(LED_GPIO_BASE) = (GPIO_CRH(LED_GPIO_BASE) & ~(0xFu << shift)) | (0x2u << shift);
    }
}
static void led_set(int on) {
    int level = LED_ACTIVE_LOW ? !on : on;
    if (level) GPIO_BSHR(LED_GPIO_BASE) = (1u << LED_PIN);
    else       GPIO_BRR(LED_GPIO_BASE)  = (1u << LED_PIN);
}

/* USART1 TX on PA9, 115200 8N1. Assumes default 8 MHz HSI clock;
 * adjust BRR when the clock tree is configured to 144 MHz. */
static void uart_init(void) {
    RCC_APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_USART1EN;
    /* PA9: alternate-function push-pull, 50 MHz (0xB) */
    GPIO_CRH(GPIOA_BASE) = (GPIO_CRH(GPIOA_BASE) & ~(0xFu << 4)) | (0xBu << 4);
    USART_BRR = 8000000u / 115200u; /* ~69 */
    USART_CR1 = (1u << 13) | (1u << 3); /* UE | TE */
}
static void uart_putc(char c) {
    while (!(USART_SR & (1u << 7))) { } /* TXE */
    USART_DR = (uint32_t)(uint8_t)c;
}
static void uart_puts(const char *s) { while (*s) { if (*s == '\n') uart_putc('\r'); uart_putc(*s++); } }

int main(void) {
    led_init();
    uart_init();
    uart_puts("CH32V307 SPI Flash Programmer - bring-up firmware\n");
    uart_puts("Stage 1: LED blink + UART log. If you can read this, the board is alive.\n");
    uint32_t count = 0;
    for (;;) {
        led_set(1); delay(400000);
        led_set(0); delay(400000);
        if ((++count % 10u) == 0u) uart_puts("alive\n");
    }
    return 0;
}
