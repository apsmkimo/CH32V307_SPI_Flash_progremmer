#ifndef BOARD_H
#define BOARD_H
/* YD-CH32V307VCT6 (VCC-GND Studio) onboard LEDs, hardware-verified 2026-12-16:
 * LED_RED = PA15, LED_BLUE = PB4. Both are JTAG pins, so firmware must
 * disable JTAG while keeping SWD (PA13/PA14) enabled. */
#define LED_RED_PORT  0x40010800u /* GPIOA */
#define LED_RED_PIN   15
#define LED_BLUE_PORT 0x40010C00u /* GPIOB */
#define LED_BLUE_PIN  4
/* UART1 (future stage): TX = PA9, RX = PA10, 115200 8N1. */
#endif
