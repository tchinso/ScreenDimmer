#define WIN32_LEAN_AND_MEAN
#include "display_rotation.h"

#include <stdlib.h>
#include <wchar.h>

typedef struct {
    wchar_t name[CCHDEVICENAME];
    wchar_t path[ARRAYSIZE(((DISPLAY_DEVICEW *)0)->DeviceID)];
} DisplayIdentity;

typedef struct RotationState {
    wchar_t path[ARRAYSIZE(((DisplayIdentity *)0)->path)];
    DWORD orientation;
    struct RotationState *next;
} RotationState;

static RotationState *g_rotations;

static BOOL read_device_path(const wchar_t *name, wchar_t *path)
{
    DWORD index;

    path[0] = L'\0';
    for (index = 0; ; index++) {
        DISPLAY_DEVICEW device = {0};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(name, index, &device, EDD_GET_DEVICE_INTERFACE_NAME)) break;
        if (!(device.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
        /* A GDI display source can be shared by cloned monitors. */
        if (path[0] || !device.DeviceID[0]) return FALSE;
        wcscpy(path, device.DeviceID);
    }
    return path[0] != L'\0';
}

static BOOL identify_monitor(HMONITOR monitor, DisplayIdentity *display)
{
    MONITORINFOEXW info = {0};

    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info)) return FALSE;
    wcscpy(display->name, info.szDevice);
    return read_device_path(display->name, display->path);
}

static BOOL device_path_matches(const DisplayIdentity *display)
{
    wchar_t path[ARRAYSIZE(display->path)];

    return read_device_path(display->name, path) && _wcsicmp(path, display->path) == 0;
}

static BOOL read_mode(const DisplayIdentity *display, DEVMODEW *mode)
{
    const DWORD fields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;

    ZeroMemory(mode, sizeof(*mode));
    mode->dmSize = sizeof(*mode);
    return EnumDisplaySettingsExW(display->name, ENUM_CURRENT_SETTINGS, mode, 0) &&
           (mode->dmFields & fields) == fields && mode->dmDisplayOrientation <= DMDO_270 &&
           mode->dmPelsWidth > 0 && mode->dmPelsHeight > 0;
}

static LONG change_orientation(const DisplayIdentity *display, const DEVMODEW *current, DWORD orientation,
                               BOOL *attempted)
{
    DEVMODEW mode = *current;
    LONG status;

    if (current->dmDisplayOrientation == orientation) return DISP_CHANGE_SUCCESSFUL;
    if ((current->dmDisplayOrientation ^ orientation) & 1) {
        mode.dmPelsWidth = current->dmPelsHeight;
        mode.dmPelsHeight = current->dmPelsWidth;
    }
    mode.dmDisplayOrientation = orientation;
    mode.dmFields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;
    status = ChangeDisplaySettingsExW(display->name, &mode, NULL, CDS_TEST, NULL);
    if (status != DISP_CHANGE_SUCCESSFUL) return status;
    if (!device_path_matches(display)) return DISP_CHANGE_BADPARAM;
    if (attempted) *attempted = TRUE;
    return ChangeDisplaySettingsExW(display->name, &mode, NULL, CDS_FULLSCREEN, NULL);
}

static RotationState **find_rotation(const wchar_t *path)
{
    RotationState **entry = &g_rotations;

    while (*entry && _wcsicmp((*entry)->path, path) != 0) entry = &(*entry)->next;
    return entry;
}

static BOOL rotation_result(LONG status, LONG *error)
{
    if (error) *error = status;
    return status == DISP_CHANGE_SUCCESSFUL;
}

BOOL display_rotation_apply(HMONITOR monitor, int quarter_turns, LONG *error)
{
    DisplayIdentity display;
    DEVMODEW current;
    RotationState **entry, *state;
    DWORD target;
    LONG status;
    BOOL attempted = FALSE;
    BOOL retain_baseline;

    if (quarter_turns < -2 || quarter_turns > 2 || quarter_turns == 0 ||
        !identify_monitor(monitor, &display)) {
        return rotation_result(DISP_CHANGE_BADPARAM, error);
    }
    if (!read_mode(&display, &current)) return rotation_result(DISP_CHANGE_BADMODE, error);

    entry = find_rotation(display.path);
    state = *entry;
    if (!state) {
        state = calloc(1, sizeof(*state));
        if (!state) return rotation_result(DISP_CHANGE_FAILED, error);
        wcscpy(state->path, display.path);
        state->orientation = current.dmDisplayOrientation;
    }

    /* DEVMODE orientations increase counterclockwise. */
    target = (DWORD)(((int)current.dmDisplayOrientation + 4 - quarter_turns) % 4);
    status = change_orientation(&display, &current, target, &attempted);
    retain_baseline = status == DISP_CHANGE_SUCCESSFUL;
    if (attempted && !retain_baseline) {
        DEVMODEW observed;
        if (device_path_matches(&display) && read_mode(&display, &observed) &&
            observed.dmDisplayOrientation != current.dmDisplayOrientation) {
            retain_baseline = change_orientation(&display, &observed, current.dmDisplayOrientation, NULL) !=
                              DISP_CHANGE_SUCCESSFUL;
        }
    }
    if (!*entry) {
        if (retain_baseline) *entry = state;
        else free(state);
    }
    return rotation_result(status, error);
}

static LONG restore_orientation(const DisplayIdentity *display, DWORD orientation)
{
    DEVMODEW current;

    if (!read_mode(display, &current)) return DISP_CHANGE_BADMODE;
    return change_orientation(display, &current, orientation, NULL);
}

BOOL display_rotation_restore(HMONITOR monitor, LONG *error)
{
    DisplayIdentity display;
    RotationState **entry, *state;
    LONG status;

    if (!identify_monitor(monitor, &display)) return rotation_result(DISP_CHANGE_BADPARAM, error);
    entry = find_rotation(display.path);
    state = *entry;
    if (!state) return rotation_result(DISP_CHANGE_SUCCESSFUL, error);

    status = restore_orientation(&display, state->orientation);
    if (status == DISP_CHANGE_SUCCESSFUL) {
        *entry = state->next;
        free(state);
    }
    return rotation_result(status, error);
}

typedef struct {
    const wchar_t *path;
    DisplayIdentity display;
    BOOL found;
} DisplaySearch;

static BOOL CALLBACK find_active_monitor(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM parameter)
{
    DisplaySearch *search = (DisplaySearch *)parameter;
    (void)dc;
    (void)rect;

    if (identify_monitor(monitor, &search->display) &&
        _wcsicmp(search->display.path, search->path) == 0) {
        search->found = TRUE;
        return FALSE;
    }
    return TRUE;
}

void display_rotation_restore_all(void)
{
    while (g_rotations) {
        RotationState *state = g_rotations;
        DisplaySearch search = {0};

        search.path = state->path;
        EnumDisplayMonitors(NULL, NULL, find_active_monitor, (LPARAM)&search);
        if (search.found) restore_orientation(&search.display, state->orientation);
        g_rotations = state->next;
        free(state);
    }
}
