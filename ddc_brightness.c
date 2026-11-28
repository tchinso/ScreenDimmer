#define WIN32_LEAN_AND_MEAN
#include "ddc_brightness.h"

#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <physicalmonitorenumerationapi.h>
#include <stdint.h>
#include <stdlib.h>

#define VCP_LUMINANCE 0x10

typedef struct {
    DWORD minimum;
    DWORD maximum;
    DWORD original;
    DWORD current;
    DWORD previous;
    BOOL use_vcp;
    BOOL current_known;
} DdcMonitor;

struct DdcBrightness {
    DWORD count;
    PHYSICAL_MONITOR *physical;
    DdcMonitor *monitors;
};

static BOOL probe_brightness(HANDLE handle, DdcMonitor *monitor)
{
    MC_VCP_CODE_TYPE type;

    if (!GetMonitorBrightness(handle, &monitor->minimum, &monitor->current,
                              &monitor->maximum) ||
        monitor->maximum <= monitor->minimum ||
        monitor->current < monitor->minimum || monitor->current > monitor->maximum) {
        if (!GetVCPFeatureAndVCPFeatureReply(handle, VCP_LUMINANCE, &type,
                                            &monitor->current, &monitor->maximum) ||
            type != MC_SET_PARAMETER || monitor->maximum == 0 ||
            monitor->current > monitor->maximum) {
            return FALSE;
        }
        monitor->use_vcp = TRUE;
        monitor->minimum = 0;
    }
    monitor->original = monitor->current;
    monitor->current_known = TRUE;
    return TRUE;
}

static BOOL set_raw_brightness(DdcBrightness *ddc, DWORD index, DWORD value)
{
    DdcMonitor *monitor = &ddc->monitors[index];
    HANDLE handle = ddc->physical[index].hPhysicalMonitor;

    if (monitor->current_known && monitor->current == value) return TRUE;
    if (!(monitor->use_vcp ? SetVCPFeature(handle, VCP_LUMINANCE, value)
                           : SetMonitorBrightness(handle, value))) {
        /* The monitor may have applied a command whose status could not be confirmed. */
        monitor->current_known = FALSE;
        return FALSE;
    }
    monitor->current = value;
    monitor->current_known = TRUE;
    return TRUE;
}

DdcBrightness *ddc_brightness_open(HMONITOR monitor, int *current_percent)
{
    DWORD count;
    DdcBrightness *ddc;

    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(monitor, &count) || !count) {
        return NULL;
    }

    ddc = calloc(1, sizeof(*ddc));
    if (!ddc) return NULL;
    ddc->physical = calloc(count, sizeof(*ddc->physical));
    ddc->monitors = calloc(count, sizeof(*ddc->monitors));
    if (!ddc->physical || !ddc->monitors) {
        ddc_brightness_close(ddc);
        return NULL;
    }
    ddc->count = count;
    if (!GetPhysicalMonitorsFromHMONITOR(monitor, count, ddc->physical)) {
        ddc_brightness_close(ddc);
        return NULL;
    }

    /* Cloned displays share an overlay, so every physical display must support DDC. */
    for (DWORD i = 0; i < count; ++i) {
        HANDLE handle = ddc->physical[i].hPhysicalMonitor;
        if (!handle || handle == INVALID_HANDLE_VALUE ||
            !probe_brightness(handle, &ddc->monitors[i])) {
            ddc_brightness_close(ddc);
            return NULL;
        }
    }

    if (current_percent) {
        const DdcMonitor *first = &ddc->monitors[0];
        DWORD span = first->maximum - first->minimum;
        *current_percent = (int)(((uint64_t)(first->current - first->minimum) * 100 +
                                  span / 2) / span);
    }
    return ddc;
}

BOOL ddc_brightness_set(DdcBrightness *ddc, int percent)
{
    if (!ddc || percent < 0 || percent > 100) return FALSE;

    for (DWORD i = 0; i < ddc->count; ++i) {
        DdcMonitor *monitor = &ddc->monitors[i];
        DWORD span = monitor->maximum - monitor->minimum;
        DWORD target = monitor->minimum + (DWORD)(((uint64_t)span * percent + 50) / 100);

        monitor->previous = monitor->current;
        if (!set_raw_brightness(ddc, i, target)) {
            if (ddc->count > 1) set_raw_brightness(ddc, i, monitor->previous);
            while (i > 0) {
                --i;
                set_raw_brightness(ddc, i, ddc->monitors[i].previous);
            }
            return FALSE;
        }
    }
    return TRUE;
}

BOOL ddc_brightness_restore(DdcBrightness *ddc)
{
    BOOL restored = TRUE;

    if (!ddc) return TRUE;
    for (DWORD i = 0; i < ddc->count; ++i) {
        if (!set_raw_brightness(ddc, i, ddc->monitors[i].original)) restored = FALSE;
    }
    return restored;
}

void ddc_brightness_close(DdcBrightness *ddc)
{
    if (!ddc) return;
    for (DWORD i = 0; i < ddc->count; ++i) {
        HANDLE handle = ddc->physical[i].hPhysicalMonitor;
        if (handle && handle != INVALID_HANDLE_VALUE) DestroyPhysicalMonitor(handle);
    }
    free(ddc->physical);
    free(ddc->monitors);
    free(ddc);
}
