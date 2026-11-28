#ifndef DDC_BRIGHTNESS_H
#define DDC_BRIGHTNESS_H

#include <windows.h>

typedef struct DdcBrightness DdcBrightness;

DdcBrightness *ddc_brightness_open(HMONITOR monitor, int *current_percent);
BOOL ddc_brightness_set(DdcBrightness *ddc, int percent);
BOOL ddc_brightness_restore(DdcBrightness *ddc);
void ddc_brightness_close(DdcBrightness *ddc);

#endif
