#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "wmi_brightness.h"

#include <cfgmgr32.h>
#include <setupapi.h>
#include <stdlib.h>
#include <wchar.h>
#include <wbemidl.h>

struct WmiBrightness {
    IWbemServices *services;
    IWbemClassObject *parameters;
    BSTR method;
    BSTR path;
    BYTE initial;
    BYTE applied;
    BOOL applied_known;
    BOOL restore_needed;
    BOOL uninitialize_com;
    BYTE supported[101];
};

static BOOL monitor_instance_id(HMONITOR monitor, wchar_t id[MAX_DEVICE_ID_LEN])
{
    MONITORINFOEXW info = {0};
    DISPLAY_DEVICEW display;
    wchar_t interface_path[ARRAYSIZE(display.DeviceID)] = L"";
    SP_DEVICE_INTERFACE_DATA interface_data = {0};
    SP_DEVINFO_DATA device = {0};
    HDEVINFO devices;
    BOOL found = FALSE;
    DWORD index;

    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info)) return FALSE;

    for (index = 0; ; index++) {
        ZeroMemory(&display, sizeof(display));
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(info.szDevice, index, &display, EDD_GET_DEVICE_INTERFACE_NAME)) break;
        if (!(display.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
        if (interface_path[0] || !display.DeviceID[0]) return FALSE;
        wcscpy(interface_path, display.DeviceID);
    }
    if (!interface_path[0]) return FALSE;

    devices = SetupDiCreateDeviceInfoList(NULL, NULL);
    if (devices == INVALID_HANDLE_VALUE) return FALSE;
    interface_data.cbSize = sizeof(interface_data);
    device.cbSize = sizeof(device);
    /* The documented size-query failure still fills in the device info. */
    if (SetupDiOpenDeviceInterfaceW(devices, interface_path, 0, &interface_data) &&
        !SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, NULL, 0, NULL, &device) &&
        GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        found = SetupDiGetDeviceInstanceIdW(devices, &device, id, MAX_DEVICE_ID_LEN, NULL);
    }
    SetupDiDestroyDeviceInfoList(devices);
    return found;
}

static BOOL matches_device_id(const wchar_t *name, const wchar_t *device_id)
{
    size_t length = wcslen(device_id);
    const wchar_t *ordinal;

    if (_wcsnicmp(name, device_id, length) != 0) return FALSE;
    /* WMI appends a numeric instance index to the monitor's PnP ID. */
    ordinal = name + length;
    if (*ordinal++ != L'_' || *ordinal < L'0' || *ordinal > L'9') return FALSE;
    return ordinal[wcsspn(ordinal, L"0123456789")] == L'\0';
}

static BSTR string_property(IWbemClassObject *instance, const wchar_t *property)
{
    VARIANT value;

    VariantInit(&value);
    if (SUCCEEDED(IWbemClassObject_Get(instance, property, 0, &value, NULL, NULL)) &&
        V_VT(&value) == VT_BSTR) {
        return V_BSTR(&value);
    }
    VariantClear(&value);
    return NULL;
}

static IWbemClassObject *find_active_instance(IWbemServices *services, BSTR class_name,
                                               const wchar_t *name, BOOL is_device_id)
{
    IEnumWbemClassObject *enumerator = NULL;
    IWbemClassObject *matched = NULL;
    HRESULT hr;

    hr = IWbemServices_CreateInstanceEnum(services, class_name,
                                          WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                          NULL, &enumerator);
    if (FAILED(hr)) return NULL;

    for (;;) {
        IWbemClassObject *instance = NULL;
        ULONG count = 0;
        VARIANT active;
        BSTR instance_name = NULL;
        BOOL matches = FALSE;

        hr = IEnumWbemClassObject_Next(enumerator, 2000, 1, &instance, &count);
        if (hr != WBEM_S_NO_ERROR || count != 1) {
            if (instance) IWbemClassObject_Release(instance);
            break;
        }

        VariantInit(&active);
        if (SUCCEEDED(IWbemClassObject_Get(instance, L"Active", 0, &active, NULL, NULL)) &&
            V_VT(&active) == VT_BOOL && V_BOOL(&active) == VARIANT_TRUE) {
            instance_name = string_property(instance, L"InstanceName");
            if (instance_name) {
                matches = is_device_id ? matches_device_id(instance_name, name)
                                       : _wcsicmp(instance_name, name) == 0;
            }
        }
        VariantClear(&active);
        SysFreeString(instance_name);

        if (matches && !matched) {
            matched = instance;
            continue;
        }
        IWbemClassObject_Release(instance);
        if (matches) break; /* Multiple active matches are ambiguous. */
    }

    IEnumWbemClassObject_Release(enumerator);
    if (hr == WBEM_S_FALSE) return matched;
    if (matched) IWbemClassObject_Release(matched);
    return NULL;
}

static BOOL read_levels(IWbemClassObject *instance, WmiBrightness *brightness)
{
    VARIANT value;
    SAFEARRAY *levels;
    LONG first, last, index;
    BOOL valid = FALSE;

    VariantInit(&value);
    if (FAILED(IWbemClassObject_Get(instance, L"CurrentBrightness", 0, &value, NULL, NULL)) ||
        V_VT(&value) != VT_UI1 || V_UI1(&value) > 100) {
        VariantClear(&value);
        return FALSE;
    }
    brightness->initial = V_UI1(&value);
    VariantClear(&value);

    if (SUCCEEDED(IWbemClassObject_Get(instance, L"Level", 0, &value, NULL, NULL)) &&
        V_VT(&value) == (VT_ARRAY | VT_UI1) && (levels = V_ARRAY(&value)) &&
        SafeArrayGetDim(levels) == 1 &&
        SUCCEEDED(SafeArrayGetLBound(levels, 1, &first)) &&
        SUCCEEDED(SafeArrayGetUBound(levels, 1, &last)) &&
        last >= first && (LONGLONG)last - first < 256) {
        for (index = first; ; index++) {
            BYTE level;
            if (FAILED(SafeArrayGetElement(levels, &index, &level)) || level > 100) break;
            brightness->supported[level] = TRUE;
            if (index == last) {
                valid = brightness->supported[brightness->initial];
                break;
            }
        }
    }
    VariantClear(&value);
    return valid;
}

WmiBrightness *wmi_brightness_open(HMONITOR monitor, int *current_percentage)
{
    wchar_t device_id[MAX_DEVICE_ID_LEN];
    WmiBrightness *brightness;
    IWbemLocator *locator = NULL;
    IWbemClassObject *levels = NULL, *methods = NULL, *class_object = NULL, *signature = NULL;
    BSTR namespace = NULL, levels_class = NULL, methods_class = NULL, instance_name = NULL;
    HRESULT hr;
    BOOL opened = FALSE;

    if (!monitor_instance_id(monitor, device_id)) return NULL;
    brightness = calloc(1, sizeof(*brightness));
    if (!brightness) return NULL;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) goto done;
    brightness->uninitialize_com = SUCCEEDED(hr);
    namespace = SysAllocString(L"ROOT\\WMI");
    levels_class = SysAllocString(L"WmiMonitorBrightness");
    methods_class = SysAllocString(L"WmiMonitorBrightnessMethods");
    brightness->method = SysAllocString(L"WmiSetBrightness");
    if (!namespace || !levels_class || !methods_class || !brightness->method) goto done;

    hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWbemLocator, (void **)&locator);
    if (FAILED(hr)) goto done;
    hr = IWbemLocator_ConnectServer(locator, namespace, NULL, NULL, NULL,
                                    WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL, &brightness->services);
    if (FAILED(hr)) goto done;
    hr = CoSetProxyBlanket((IUnknown *)brightness->services, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE,
                           NULL, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (FAILED(hr)) goto done;

    levels = find_active_instance(brightness->services, levels_class, device_id, TRUE);
    if (!levels || !read_levels(levels, brightness)) goto done;
    instance_name = string_property(levels, L"InstanceName");
    if (!instance_name) goto done;
    methods = find_active_instance(brightness->services, methods_class, instance_name, FALSE);
    if (!methods) goto done;
    brightness->path = string_property(methods, L"__RELPATH");
    if (!brightness->path) goto done;

    hr = IWbemServices_GetObject(brightness->services, methods_class, 0, NULL, &class_object, NULL);
    if (FAILED(hr)) goto done;
    hr = IWbemClassObject_GetMethod(class_object, brightness->method, 0, &signature, NULL);
    if (FAILED(hr) || !signature) goto done;
    hr = IWbemClassObject_SpawnInstance(signature, 0, &brightness->parameters);
    if (FAILED(hr)) goto done;

    brightness->applied = brightness->initial;
    brightness->applied_known = TRUE;
    if (current_percentage) *current_percentage = brightness->initial;
    opened = TRUE;

done:
    if (signature) IWbemClassObject_Release(signature);
    if (class_object) IWbemClassObject_Release(class_object);
    if (methods) IWbemClassObject_Release(methods);
    if (levels) IWbemClassObject_Release(levels);
    if (locator) IWbemLocator_Release(locator);
    SysFreeString(instance_name);
    SysFreeString(methods_class);
    SysFreeString(levels_class);
    SysFreeString(namespace);
    if (!opened) {
        wmi_brightness_close(brightness);
        return NULL;
    }
    return brightness;
}

static BOOL apply_level(WmiBrightness *brightness, BYTE level)
{
    IWbemClassObject *output = NULL;
    VARIANT value;
    HRESULT hr;
    BOOL applied;

    VariantInit(&value);
    V_VT(&value) = VT_I4;
    V_I4(&value) = 0;
    hr = IWbemClassObject_Put(brightness->parameters, L"Timeout", 0, &value, 0);
    if (FAILED(hr)) return FALSE;
    V_VT(&value) = VT_UI1;
    V_UI1(&value) = level;
    hr = IWbemClassObject_Put(brightness->parameters, L"Brightness", 0, &value, 0);
    if (FAILED(hr)) return FALSE;

    hr = IWbemServices_ExecMethod(brightness->services, brightness->path, brightness->method,
                                  0, NULL, brightness->parameters, &output, NULL);
    applied = hr == WBEM_S_NO_ERROR;
    /* Some monitor providers report success without an output object. */
    if (output) {
        VariantInit(&value);
        applied = applied &&
                  SUCCEEDED(IWbemClassObject_Get(output, L"ReturnValue", 0, &value, NULL, NULL)) &&
                  V_VT(&value) == VT_I4 && V_I4(&value) == 0;
        VariantClear(&value);
        IWbemClassObject_Release(output);
    }

    brightness->applied_known = applied;
    if (applied) {
        brightness->applied = level;
        brightness->restore_needed = level != brightness->initial;
    } else if (level != brightness->initial) {
        /* A failed method call can leave the actual level unknown. */
        brightness->restore_needed = TRUE;
    }
    return applied;
}

BOOL wmi_brightness_set(WmiBrightness *brightness, int percentage)
{
    int candidate, closest = 0, distance = 101;

    if (percentage < 0) percentage = 0;
    if (percentage > 100) percentage = 100;
    for (candidate = 0; candidate <= 100; candidate++) {
        int difference = abs(percentage - candidate);
        if (brightness->supported[candidate] && difference < distance) {
            distance = difference;
            closest = candidate;
        }
    }
    if (brightness->applied_known && closest == brightness->applied) return TRUE;
    return apply_level(brightness, (BYTE)closest);
}

BOOL wmi_brightness_restore(WmiBrightness *brightness)
{
    return !brightness->restore_needed || apply_level(brightness, brightness->initial);
}

void wmi_brightness_close(WmiBrightness *brightness)
{
    if (!brightness) return;
    if (brightness->parameters) IWbemClassObject_Release(brightness->parameters);
    if (brightness->services) IWbemServices_Release(brightness->services);
    SysFreeString(brightness->method);
    SysFreeString(brightness->path);
    if (brightness->uninitialize_com) CoUninitialize();
    free(brightness);
}
