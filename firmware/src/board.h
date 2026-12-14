#pragma once
/* Board configuration for bring-up firmware.
 * TODO: confirm against the actual main board and adjust.
 * Default LED: PC13 (common on CH32V307 dev boards), active low. */
#define LED_GPIO_BASE   0x40011000u /* GPIOC */
#define LED_RCC_APB2EN  (1u << 4)   /* IOPCEN */
#define LED_PIN         13
#define LED_ACTIVE_LOW  1
