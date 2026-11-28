#ifndef WMI_BRIGHTNESS_H
#define WMI_BRIGHTNESS_H

#include <windows.h>

typedef struct WmiBrightness WmiBrightness;

/* Use each target on the same thread that opened it. */
WmiBrightness *wmi_brightness_open(HMONITOR monitor, int *current_percentage);
BOOL wmi_brightness_set(WmiBrightness *brightness, int percentage);
BOOL wmi_brightness_restore(WmiBrightness *brightness);
void wmi_brightness_close(WmiBrightness *brightness);

#endif
