#ifndef FTX_TX_H
#define FTX_TX_H

#include <stdint.h>

void ftx_tx_prepare(const uint8_t payload[10], int ft4, unsigned audio_hz);
void ftx_tx_start(void);
void ftx_tx_stop(void);
int ftx_tx_active(void);
int ftx_tx_done(void);
uint32_t ftx_tx_total_samples(void);
uint32_t ftx_tx_sent_samples(void);
unsigned long ftx_tx_duration_ms(void);

/* Interrupt-safe: called from the 7300 SSIF TX pump with six samples at a
 * time.  All arithmetic is integer-only and no firmware or libc function is
 * called from here. */
void ftx_tx_fill(int16_t *out, unsigned count);

#endif
