#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Graphics
#define WIDL_using_Windows_Graphics_Capture
#define WIDL_using_Windows_Graphics_DirectX
#define WIDL_using_Windows_Graphics_DirectX_Direct3D11
#include "display_mirror.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <roapi.h>
#include <stdlib.h>
#include <windows.graphics.capture.interop.h>
#include <winstring.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

/* This D3D11 interop header is unavailable in MinGW. */
typedef HRESULT (WINAPI *CreateCaptureDevice)(IDXGIDevice *, IInspectable **);
typedef HRESULT (WINAPI *InitializeRuntime)(RO_INIT_TYPE);
typedef void (WINAPI *UninitializeRuntime)(void);
typedef HRESULT (WINAPI *GetActivationFactory)(HSTRING, REFIID, void **);
typedef HRESULT (WINAPI *CreateStringReference)(PCWSTR, UINT32, HSTRING_HEADER *, HSTRING *);

typedef struct DxgiSurfaceAccess DxgiSurfaceAccess;

typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(DxgiSurfaceAccess *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(DxgiSurfaceAccess *);
    ULONG (STDMETHODCALLTYPE *Release)(DxgiSurfaceAccess *);
    HRESULT (STDMETHODCALLTYPE *GetInterface)(DxgiSurfaceAccess *, REFIID, void **);
} DxgiSurfaceAccessVtbl;

struct DxgiSurfaceAccess {
    const DxgiSurfaceAccessVtbl *lpVtbl;
};

static const IID iid_dxgi_surface_access =
    { 0xa9b3d012, 0x3df2, 0x4ee3, { 0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1 } };

typedef HRESULT (WINAPI *GetWindowsVersion)(OSVERSIONINFOW *);

struct DisplayMirror {
    HMODULE runtime_library;
    HMODULE graphics_library;
    HMODULE compiler_library;
    InitializeRuntime initialize_runtime;
    UninitializeRuntime release_runtime;
    GetActivationFactory get_activation_factory;
    CreateStringReference create_string_reference;
    PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN create_device_and_swap_chain;
    CreateCaptureDevice create_capture_device;
    pD3DCompile compile_shader;
    HWND window;
    BOOL uninitialize_runtime;
    BOOL ready_to_render;
    BOOL visible;
    BOOL has_frame;
    BOOL redraw;
    ULONGLONG started;
    SizeInt32 size;
    IDirect3D11CaptureFramePool *pool;
    IGraphicsCaptureSession *session;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain *swap_chain;
    ID3D11RenderTargetView *target;
    ID3D11Texture2D *image;
    ID3D11ShaderResourceView *image_view;
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *pixel;
    ID3D11Buffer *axes;
    ID3D11SamplerState *sampler;
};

static const wchar_t projection_class[] = L"ScreenDimmerMirror";

static const char projection_shader[] =
    "struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };"
    "Vertex vertex_main(uint index : SV_VertexID) {"
    "  Vertex v;"
    "  v.uv = float2((index << 1) & 2, index & 2);"
    "  v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);"
    "  return v;"
    "}"
    "Texture2D<float4> image : register(t0);"
    "SamplerState sample_image : register(s0);"
    "cbuffer Axes : register(b0) { float4 axes; };"
    "float4 pixel_main(Vertex v) : SV_Target {"
    "  return float4(image.Sample(sample_image, v.uv * axes.xy + axes.zw).rgb, 1);"
    "}";

#define RELEASE(object) do { \
    if (object) { \
        (object)->lpVtbl->Release(object); \
        (object) = NULL; \
    } \
} while (0)

static BOOL capture_exclusion_supported(void)
{
    HMODULE system = GetModuleHandleW(L"ntdll.dll");
    OSVERSIONINFOW version = {0};
    union {
        FARPROC address;
        GetWindowsVersion function;
    } get_version;

    if (!system) return FALSE;
    get_version.address = GetProcAddress(system, "RtlGetVersion");
    version.dwOSVersionInfoSize = sizeof(version);
    return get_version.function && get_version.function(&version) == 0 &&
           (version.dwMajorVersion > 10 ||
            (version.dwMajorVersion == 10 && version.dwBuildNumber >= 19041));
}

static BOOL load_api(DisplayMirror *mirror)
{
    mirror->runtime_library = LoadLibraryExW(L"combase.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    mirror->graphics_library = LoadLibraryExW(L"d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    mirror->compiler_library = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mirror->runtime_library || !mirror->graphics_library || !mirror->compiler_library) return FALSE;

#define LOAD_PROC(library, symbol, type, member) do { \
    union { FARPROC address; type function; } proc; \
    proc.address = GetProcAddress(mirror->library, symbol); \
    if (!proc.address) return FALSE; \
    mirror->member = proc.function; \
} while (0)
    LOAD_PROC(runtime_library, "RoInitialize", InitializeRuntime, initialize_runtime);
    LOAD_PROC(runtime_library, "RoUninitialize", UninitializeRuntime, release_runtime);
    LOAD_PROC(runtime_library, "RoGetActivationFactory", GetActivationFactory, get_activation_factory);
    LOAD_PROC(runtime_library, "WindowsCreateStringReference", CreateStringReference, create_string_reference);
    LOAD_PROC(graphics_library, "D3D11CreateDeviceAndSwapChain", PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN,
              create_device_and_swap_chain);
    LOAD_PROC(graphics_library, "CreateDirect3D11DeviceFromDXGIDevice", CreateCaptureDevice, create_capture_device);
    LOAD_PROC(compiler_library, "D3DCompile", pD3DCompile, compile_shader);
#undef LOAD_PROC
    return TRUE;
}

static HRESULT activate(DisplayMirror *mirror, const wchar_t *name, REFIID iid, void **instance)
{
    HSTRING runtime_class;
    HSTRING_HEADER header;
    HRESULT hr = mirror->create_string_reference(name, (UINT32)wcslen(name), &header, &runtime_class);

    if (SUCCEEDED(hr)) hr = mirror->get_activation_factory(runtime_class, iid, instance);
    return hr;
}

static void close_capture(IUnknown *instance)
{
    IClosable *closable = NULL;

    if (instance && SUCCEEDED(IUnknown_QueryInterface(instance, &IID_IClosable, (void **)&closable))) {
        IClosable_Close(closable);
        RELEASE(closable);
    }
}

static HRESULT open_capture_item(DisplayMirror *mirror, HMONITOR monitor, IGraphicsCaptureItem **item)
{
    IGraphicsCaptureItemInterop *factory = NULL;
    HRESULT hr = activate(mirror, L"Windows.Graphics.Capture.GraphicsCaptureItem",
                          &IID_IGraphicsCaptureItemInterop, (void **)&factory);

    if (SUCCEEDED(hr)) {
        hr = IGraphicsCaptureItemInterop_CreateForMonitor(factory, monitor, &IID_IGraphicsCaptureItem,
                                                         (void **)item);
    }
    if (SUCCEEDED(hr)) hr = IGraphicsCaptureItem_get_Size(*item, &mirror->size);
    RELEASE(factory);
    return hr;
}

static HRESULT start_capture(DisplayMirror *mirror, IGraphicsCaptureItem *item)
{
    IDXGIDevice *dxgi = NULL;
    IInspectable *device = NULL;
    IDirect3D11CaptureFramePoolStatics2 *factory = NULL;
    IGraphicsCaptureSession2 *session_options = NULL;
    HRESULT hr;

    hr = ID3D11Device_QueryInterface(mirror->device, &IID_IDXGIDevice, (void **)&dxgi);
    if (SUCCEEDED(hr)) hr = mirror->create_capture_device(dxgi, &device);
    if (SUCCEEDED(hr)) {
        hr = activate(mirror, L"Windows.Graphics.Capture.Direct3D11CaptureFramePool",
                      &IID_IDirect3D11CaptureFramePoolStatics2, (void **)&factory);
    }
    if (SUCCEEDED(hr)) {
        hr = IDirect3D11CaptureFramePoolStatics2_CreateFreeThreaded(
            factory, (IDirect3DDevice *)device, DirectXPixelFormat_B8G8R8A8UIntNormalized,
            2, mirror->size, &mirror->pool);
    }
    if (SUCCEEDED(hr)) {
        hr = IDirect3D11CaptureFramePool_CreateCaptureSession(mirror->pool, item, &mirror->session);
    }
    if (SUCCEEDED(hr)) {
        hr = IGraphicsCaptureSession_QueryInterface(mirror->session, &IID_IGraphicsCaptureSession2,
                                                    (void **)&session_options);
    }
    if (SUCCEEDED(hr)) hr = IGraphicsCaptureSession2_put_IsCursorCaptureEnabled(session_options, FALSE);
    if (SUCCEEDED(hr)) hr = IGraphicsCaptureSession_StartCapture(mirror->session);
    RELEASE(session_options);
    RELEASE(factory);
    RELEASE(device);
    RELEASE(dxgi);
    return hr;
}

static HRESULT prepare_projection(DisplayMirror *mirror)
{
    DXGI_SWAP_CHAIN_DESC swap = {0};
    D3D11_TEXTURE2D_DESC image = {0};
    D3D11_BUFFER_DESC axes = {0};
    D3D11_SAMPLER_DESC sampler = {0};
    ID3D11Multithread *threading = NULL;
    ID3D11Texture2D *back = NULL;
    ID3DBlob *vertex = NULL, *pixel = NULL;
    HRESULT hr;

    swap.BufferDesc.Width = (UINT)mirror->size.Width;
    swap.BufferDesc.Height = (UINT)mirror->size.Height;
    swap.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    swap.SampleDesc.Count = 1;
    swap.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap.BufferCount = 1;
    swap.OutputWindow = mirror->window;
    swap.Windowed = TRUE;
    swap.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    hr = mirror->create_device_and_swap_chain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                               D3D11_SDK_VERSION, &swap, &mirror->swap_chain, &mirror->device,
                                               NULL, &mirror->context);
    if (SUCCEEDED(hr)) {
        hr = ID3D11DeviceContext_QueryInterface(mirror->context, &IID_ID3D11Multithread,
                                                (void **)&threading);
    }
    if (SUCCEEDED(hr)) ID3D11Multithread_SetMultithreadProtected(threading, TRUE);
    if (SUCCEEDED(hr)) {
        hr = IDXGISwapChain_GetBuffer(mirror->swap_chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateRenderTargetView(mirror->device, (ID3D11Resource *)back, NULL,
                                                &mirror->target);
    }
    if (SUCCEEDED(hr)) {
        image.Width = (UINT)mirror->size.Width;
        image.Height = (UINT)mirror->size.Height;
        image.MipLevels = image.ArraySize = image.SampleDesc.Count = 1;
        image.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        image.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        hr = ID3D11Device_CreateTexture2D(mirror->device, &image, NULL, &mirror->image);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateShaderResourceView(mirror->device, (ID3D11Resource *)mirror->image,
                                                  NULL, &mirror->image_view);
    }
    if (SUCCEEDED(hr)) {
        hr = mirror->compile_shader(projection_shader, sizeof(projection_shader) - 1, NULL, NULL, NULL,
                                    "vertex_main", "vs_4_0", 0, 0, &vertex, NULL);
    }
    if (SUCCEEDED(hr)) {
        hr = mirror->compile_shader(projection_shader, sizeof(projection_shader) - 1, NULL, NULL, NULL,
                                    "pixel_main", "ps_4_0", 0, 0, &pixel, NULL);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateVertexShader(mirror->device, ID3D10Blob_GetBufferPointer(vertex),
                                             ID3D10Blob_GetBufferSize(vertex), NULL, &mirror->vertex);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreatePixelShader(mirror->device, ID3D10Blob_GetBufferPointer(pixel),
                                            ID3D10Blob_GetBufferSize(pixel), NULL, &mirror->pixel);
    }
    if (SUCCEEDED(hr)) {
        axes.ByteWidth = 4 * sizeof(float);
        axes.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        hr = ID3D11Device_CreateBuffer(mirror->device, &axes, NULL, &mirror->axes);
    }
    if (SUCCEEDED(hr)) {
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler.MaxAnisotropy = 1;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        hr = ID3D11Device_CreateSamplerState(mirror->device, &sampler, &mirror->sampler);
    }

    RELEASE(pixel);
    RELEASE(vertex);
    RELEASE(back);
    RELEASE(threading);
    return hr;
}

static HRESULT copy_frame(DisplayMirror *mirror, IDirect3D11CaptureFrame *frame)
{
    IDirect3DSurface *surface = NULL;
    DxgiSurfaceAccess *access = NULL;
    ID3D11Texture2D *texture = NULL;
    SizeInt32 size;
    HRESULT hr;

    hr = IDirect3D11CaptureFrame_get_ContentSize(frame, &size);
    if (SUCCEEDED(hr) && (size.Width != mirror->size.Width || size.Height != mirror->size.Height)) {
        hr = E_FAIL;
    }
    if (SUCCEEDED(hr)) hr = IDirect3D11CaptureFrame_get_Surface(frame, &surface);
    if (SUCCEEDED(hr)) {
        hr = IDirect3DSurface_QueryInterface(surface, &iid_dxgi_surface_access, (void **)&access);
    }
    if (SUCCEEDED(hr)) hr = access->lpVtbl->GetInterface(access, &IID_ID3D11Texture2D, (void **)&texture);
    if (SUCCEEDED(hr)) {
        ID3D11DeviceContext_CopyResource(mirror->context, (ID3D11Resource *)mirror->image,
                                         (ID3D11Resource *)texture);
        mirror->has_frame = TRUE;
        mirror->redraw = TRUE;
    }

    RELEASE(texture);
    RELEASE(access);
    RELEASE(surface);
    return hr;
}

static void draw_projection(DisplayMirror *mirror)
{
    ID3D11ShaderResourceView *unbind = NULL;
    D3D11_VIEWPORT viewport = { .Width = (float)mirror->size.Width,
                                .Height = (float)mirror->size.Height, .MaxDepth = 1.0f };

    ID3D11DeviceContext_OMSetRenderTargets(mirror->context, 1, &mirror->target, NULL);
    ID3D11DeviceContext_RSSetViewports(mirror->context, 1, &viewport);
    ID3D11DeviceContext_IASetPrimitiveTopology(mirror->context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(mirror->context, mirror->vertex, NULL, 0);
    ID3D11DeviceContext_PSSetShader(mirror->context, mirror->pixel, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(mirror->context, 0, 1, &mirror->image_view);
    ID3D11DeviceContext_PSSetSamplers(mirror->context, 0, 1, &mirror->sampler);
    ID3D11DeviceContext_PSSetConstantBuffers(mirror->context, 0, 1, &mirror->axes);
    ID3D11DeviceContext_Draw(mirror->context, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(mirror->context, 0, 1, &unbind);
}

static void update_projection(DisplayMirror *mirror)
{
    IDirect3D11CaptureFrame *frame = NULL;
    DWORD affinity = 0;
    HRESULT hr = E_FAIL;

    if (GetWindowDisplayAffinity(mirror->window, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE) {
        hr = IDirect3D11CaptureFramePool_TryGetNextFrame(mirror->pool, &frame);
        if (SUCCEEDED(hr) && frame) hr = copy_frame(mirror, frame);
    }
    if (frame) close_capture((IUnknown *)frame);
    RELEASE(frame);

    if (SUCCEEDED(hr) && mirror->has_frame && mirror->redraw) {
        draw_projection(mirror);
        if (!mirror->visible) {
            mirror->visible = SetWindowPos(mirror->window, NULL, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        }
        hr = mirror->visible ? IDXGISwapChain_Present(mirror->swap_chain, 0, DXGI_PRESENT_DO_NOT_WAIT)
                             : E_FAIL;
        mirror->redraw = hr == DXGI_ERROR_WAS_STILL_DRAWING;
        if (mirror->redraw) hr = S_OK;
    }
    if (FAILED(hr) || (!mirror->visible && GetTickCount64() - mirror->started > 2500)) {
        DestroyWindow(mirror->window);
    }
}

static LRESULT CALLBACK projection_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    DisplayMirror *mirror = (DisplayMirror *)GetWindowLongPtrW(window, GWLP_USERDATA);

    switch (message) {
    case WM_NCCREATE:
        mirror = ((const CREATESTRUCTW *)lparam)->lpCreateParams;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)mirror);
        return TRUE;
    case WM_NCDESTROY:
        mirror->window = NULL;
        mirror->visible = FALSE;
        mirror->ready_to_render = FALSE;
        close_capture((IUnknown *)mirror->session);
        close_capture((IUnknown *)mirror->pool);
        return DefWindowProcW(window, message, wparam, lparam);
    case WM_TIMER:
        if (mirror->ready_to_render) update_projection(mirror);
        return 0;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

DisplayMirror *display_mirror_open(HMONITOR monitor, BOOL horizontal, BOOL vertical)
{
    DisplayMirror *mirror;
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW window_class = { .lpfnWndProc = projection_proc, .hInstance = instance,
                                .lpszClassName = projection_class };
    MONITORINFO info = { .cbSize = sizeof(info) };
    IGraphicsCaptureItem *item = NULL;
    DWORD affinity = 0;
    HRESULT hr;

    if ((!horizontal && !vertical) || !capture_exclusion_supported() || !GetMonitorInfoW(monitor, &info)) {
        return NULL;
    }
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return NULL;
    mirror = calloc(1, sizeof(*mirror));
    if (!mirror) return NULL;

    if (!load_api(mirror)) goto failed;
    hr = mirror->initialize_runtime(RO_INIT_SINGLETHREADED);
    mirror->uninitialize_runtime = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) goto failed;
    hr = open_capture_item(mirror, monitor, &item);
    if (FAILED(hr) || mirror->size.Width <= 0 || mirror->size.Height <= 0) goto failed;

    mirror->window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                                     WS_EX_LAYERED | WS_EX_TRANSPARENT, projection_class, L"",
                                     WS_POPUP, info.rcMonitor.left, info.rcMonitor.top,
                                     info.rcMonitor.right - info.rcMonitor.left,
                                     info.rcMonitor.bottom - info.rcMonitor.top,
                                     NULL, NULL, instance, mirror);
    if (!mirror->window || !SetLayeredWindowAttributes(mirror->window, 0, 255, LWA_ALPHA) ||
        !SetWindowDisplayAffinity(mirror->window, WDA_EXCLUDEFROMCAPTURE) ||
        !GetWindowDisplayAffinity(mirror->window, &affinity) || affinity != WDA_EXCLUDEFROMCAPTURE) {
        goto failed;
    }
    if (FAILED(prepare_projection(mirror)) || !display_mirror_set(mirror, horizontal, vertical) ||
        FAILED(start_capture(mirror, item)) || !SetTimer(mirror->window, 1, 16, NULL)) {
        goto failed;
    }
    RELEASE(item);
    mirror->started = GetTickCount64();
    mirror->ready_to_render = TRUE;
    return mirror;

failed:
    RELEASE(item);
    display_mirror_close(mirror);
    return NULL;
}

BOOL display_mirror_set(DisplayMirror *mirror, BOOL horizontal, BOOL vertical)
{
    const float matrix[4] = { horizontal ? -1.0f : 1.0f, vertical ? -1.0f : 1.0f,
                              horizontal ? 1.0f : 0.0f, vertical ? 1.0f : 0.0f };

    if (!mirror || !mirror->window || !mirror->axes || (!horizontal && !vertical)) return FALSE;
    ID3D11DeviceContext_UpdateSubresource(mirror->context, (ID3D11Resource *)mirror->axes,
                                          0, NULL, matrix, 0, 0);
    mirror->redraw = TRUE;
    return TRUE;
}

BOOL display_mirror_active(const DisplayMirror *mirror)
{
    return mirror && mirror->window && mirror->ready_to_render;
}

void display_mirror_close(DisplayMirror *mirror)
{
    if (!mirror) return;
    if (mirror->window) DestroyWindow(mirror->window);
    RELEASE(mirror->session);
    RELEASE(mirror->pool);
    RELEASE(mirror->sampler);
    RELEASE(mirror->axes);
    RELEASE(mirror->pixel);
    RELEASE(mirror->vertex);
    RELEASE(mirror->image_view);
    RELEASE(mirror->image);
    RELEASE(mirror->target);
    RELEASE(mirror->swap_chain);
    RELEASE(mirror->context);
    RELEASE(mirror->device);
    if (mirror->uninitialize_runtime) mirror->release_runtime();
    if (mirror->compiler_library) FreeLibrary(mirror->compiler_library);
    if (mirror->graphics_library) FreeLibrary(mirror->graphics_library);
    if (mirror->runtime_library) FreeLibrary(mirror->runtime_library);
    free(mirror);
}
