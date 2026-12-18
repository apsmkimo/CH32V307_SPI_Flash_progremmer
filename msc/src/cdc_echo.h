/* Echo ring shared between USBFS ISR (producer) and main loop (consumer).
 * Adapted from WCH EVT USBFS SimulateCDC example (UART bridge removed). */
#ifndef CDC_ECHO_H
#define CDC_ECHO_H
#include <stdint.h>
#define CDC_ECHO_PACKETS 8
#define CDC_ECHO_PKT_LEN 64
extern volatile uint8_t  cdc_rx_buf[CDC_ECHO_PACKETS][CDC_ECHO_PKT_LEN];
extern volatile uint8_t  cdc_rx_len[CDC_ECHO_PACKETS];
extern volatile uint8_t  cdc_rx_head; /* ISR writes */
extern volatile uint8_t  cdc_rx_tail; /* main reads */
extern volatile uint8_t  cdc_rx_epoch;     /* bumped on bus
                                            * reset/config */
extern volatile uint8_t  cdc_dtr;          /* host DTR state */
extern volatile uint8_t  cdc_banner_req;   /* set on DTR assert */
void Delay_Us(uint32_t n);
void Delay_Ms(uint32_t n);
#endif
