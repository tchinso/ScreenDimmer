#ifndef BRIGHTNESS_WORKER_H
#define BRIGHTNESS_WORKER_H

#include <windows.h>

#define MAX_MONITORS 16

typedef enum {
    BRIGHTNESS_PENDING,
    BRIGHTNESS_DDC,
    BRIGHTNESS_WMI,
    BRIGHTNESS_OVERLAY
} BrightnessMode;

typedef struct {
    HMONITOR monitor;
    UINT_PTR id;
    int percent;
    BOOL force_overlay;
} BrightnessRequest;

typedef struct {
    BrightnessMode mode;
    int initial_percent;
} BrightnessResult;

BOOL brightness_worker_start(HWND window, UINT result_message);
void brightness_worker_update(const BrightnessRequest *requests, int count);
BOOL brightness_worker_result(int index, UINT_PTR id, BrightnessResult *result);
void brightness_worker_stop(void);

#endif
