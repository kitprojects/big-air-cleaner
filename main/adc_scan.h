#ifndef ADC_SCAN_H
#define ADC_SCAN_H

#include <stddef.h>

void adc_scan_init(void);
void adc_scan_update(void);
void adc_scan_get_json(char *buf, size_t buflen);

#endif
