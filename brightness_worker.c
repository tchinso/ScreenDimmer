#define WIN32_LEAN_AND_MEAN
#include "brightness_worker.h"
#include "ddc_brightness.h"
#include "wmi_brightness.h"

typedef struct {
    BrightnessRequest request;
    BrightnessResult result;
    BOOL dirty;
} BrightnessSlot;

typedef struct {
    UINT_PTR id;
    BOOL force_overlay;
    BrightnessResult result;
    DdcBrightness *ddc;
    WmiBrightness *wmi;
} BrightnessDevice;

static SRWLOCK g_lock = SRWLOCK_INIT;
static HANDLE g_wake;
static HANDLE g_thread;
static HWND g_window;
static UINT g_result_message;
static BOOL g_stopping;
static BrightnessSlot g_slots[MAX_MONITORS];

static void close_ddc(BrightnessDevice *device)
{
    if (device->ddc) {
        ddc_brightness_restore(device->ddc);
        ddc_brightness_close(device->ddc);
        device->ddc = NULL;
    }
}

static void close_wmi(BrightnessDevice *device)
{
    if (device->wmi) {
        wmi_brightness_restore(device->wmi);
        wmi_brightness_close(device->wmi);
        device->wmi = NULL;
    }
}

static void close_device(BrightnessDevice *device)
{
    close_ddc(device);
    close_wmi(device);
    device->id = 0;
}

static void open_wmi(BrightnessDevice *device, HMONITOR monitor)
{
    device->result.initial_percent = -1;
    device->wmi = wmi_brightness_open(monitor, &device->result.initial_percent);
    device->result.mode = device->wmi ? BRIGHTNESS_WMI : BRIGHTNESS_OVERLAY;
}

static void open_device(BrightnessDevice *device, const BrightnessRequest *request)
{
    device->id = request->id;
    device->force_overlay = request->force_overlay;
    device->result.initial_percent = -1;
    if (request->force_overlay) {
        device->result.mode = BRIGHTNESS_OVERLAY;
        return;
    }
    device->ddc = ddc_brightness_open(request->monitor, &device->result.initial_percent);
    device->result.mode = device->ddc ? BRIGHTNESS_DDC : BRIGHTNESS_PENDING;
}

static BOOL take_latest_request(int index, BrightnessRequest *request)
{
    BOOL current;

    AcquireSRWLockExclusive(&g_lock);
    current = !g_stopping && g_slots[index].request.id == request->id &&
              g_slots[index].request.force_overlay == request->force_overlay;
    if (current) {
        request->percent = g_slots[index].request.percent;
        g_slots[index].dirty = FALSE;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return current;
}

static BOOL apply_request(BrightnessDevice *device, int index, BrightnessRequest *request)
{
    if (!take_latest_request(index, request)) return FALSE;

    if (device->ddc && request->percent >= 0 && !ddc_brightness_set(device->ddc, request->percent)) {
        close_ddc(device);
        device->result.mode = BRIGHTNESS_PENDING;
        if (!take_latest_request(index, request)) return FALSE;
    }
    if (device->result.mode == BRIGHTNESS_PENDING) {
        open_wmi(device, request->monitor);
        if (!take_latest_request(index, request)) return FALSE;
    }
    if (device->wmi && request->percent >= 0 && !wmi_brightness_set(device->wmi, request->percent)) {
        close_wmi(device);
        device->result.mode = BRIGHTNESS_OVERLAY;
        device->result.initial_percent = -1;
    }
    return TRUE;
}

/* All native calls and COM objects belong to this thread. The UI replaces pending
   values in place, so dragging a slider never queues a backlog of hardware writes. */
static DWORD WINAPI brightness_thread(LPVOID unused)
{
    BrightnessDevice devices[MAX_MONITORS] = {0};
    int next_index = 0;
    int i;

    (void)unused;
    for (;;) {
        BrightnessRequest request = {0};
        int removed = -1;
        int index = -1;
        BrightnessDevice *device = NULL;

        AcquireSRWLockExclusive(&g_lock);
        if (g_stopping) {
            ReleaseSRWLockExclusive(&g_lock);
            break;
        }
        /* Release departed devices before opening any newly enumerated handles. */
        for (i = 0; i < MAX_MONITORS; i++) {
            int j;
            if (!devices[i].id) continue;
            for (j = 0; j < MAX_MONITORS; j++) {
                if (g_slots[j].request.id == devices[i].id &&
                    g_slots[j].request.force_overlay == devices[i].force_overlay) break;
            }
            if (j == MAX_MONITORS) {
                removed = i;
                break;
            }
        }
        if (removed < 0) {
            for (i = 0; i < MAX_MONITORS; i++) {
                int slot = (next_index + i) % MAX_MONITORS;
                if (g_slots[slot].dirty) {
                    index = slot;
                    request = g_slots[slot].request;
                    g_slots[slot].dirty = FALSE;
                    next_index = (slot + 1) % MAX_MONITORS;
                    break;
                }
            }
        }
        ReleaseSRWLockExclusive(&g_lock);

        if (removed >= 0) {
            close_device(&devices[removed]);
            continue;
        }
        if (index < 0) {
            WaitForSingleObject(g_wake, INFINITE);
            continue;
        }

        for (i = 0; i < MAX_MONITORS; i++) {
            if (devices[i].id == request.id) {
                device = &devices[i];
                break;
            }
            if (!devices[i].id && !device) device = &devices[i];
        }
        if (!device->id) open_device(device, &request);

        /* A topology change may have replaced this slot during the read-only probe. */
        if (!apply_request(device, index, &request)) continue;

        AcquireSRWLockExclusive(&g_lock);
        if (g_slots[index].request.id == request.id &&
            g_slots[index].request.force_overlay == request.force_overlay &&
            g_slots[index].result.mode != device->result.mode) {
            g_slots[index].result = device->result;
            PostMessageW(g_window, g_result_message, (WPARAM)index, 0);
        }
        ReleaseSRWLockExclusive(&g_lock);
    }

    for (i = 0; i < MAX_MONITORS; i++) close_device(&devices[i]);
    return 0;
}

BOOL brightness_worker_start(HWND window, UINT result_message)
{
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_wake) return FALSE;

    g_window = window;
    g_result_message = result_message;
    g_stopping = FALSE;
    g_thread = CreateThread(NULL, 0, brightness_thread, NULL, 0, NULL);
    if (!g_thread) {
        CloseHandle(g_wake);
        g_wake = NULL;
        return FALSE;
    }
    return TRUE;
}

void brightness_worker_update(const BrightnessRequest *requests, int count)
{
    BOOL changed = FALSE;
    int i;

    if (!g_thread) return;

    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < MAX_MONITORS; i++) {
        BrightnessSlot *slot = &g_slots[i];
        if (i >= count) {
            if (slot->request.id) {
                ZeroMemory(slot, sizeof(*slot));
                changed = TRUE;
            }
        } else if (slot->request.id != requests[i].id ||
                   slot->request.percent != requests[i].percent ||
                   slot->request.force_overlay != requests[i].force_overlay) {
            if (slot->request.id != requests[i].id ||
                slot->request.force_overlay != requests[i].force_overlay) {
                slot->result.mode = BRIGHTNESS_PENDING;
            }
            slot->request = requests[i];
            slot->dirty = TRUE;
            changed = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (changed) SetEvent(g_wake);
}

BOOL brightness_worker_result(int index, UINT_PTR id, BrightnessResult *result)
{
    BOOL ready;

    if (index < 0 || index >= MAX_MONITORS || !id) return FALSE;
    AcquireSRWLockShared(&g_lock);
    ready = g_slots[index].request.id == id &&
            g_slots[index].result.mode != BRIGHTNESS_PENDING;
    if (ready) *result = g_slots[index].result;
    ReleaseSRWLockShared(&g_lock);
    return ready;
}

void brightness_worker_stop(void)
{
    if (!g_thread) return;

    AcquireSRWLockExclusive(&g_lock);
    g_stopping = TRUE;
    ReleaseSRWLockExclusive(&g_lock);
    SetEvent(g_wake);
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
    CloseHandle(g_wake);
    g_thread = NULL;
    g_wake = NULL;
    ZeroMemory(g_slots, sizeof(g_slots));
}
